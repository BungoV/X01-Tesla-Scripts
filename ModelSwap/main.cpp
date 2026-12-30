// ModelSwap 1.1 - General, .recx-driven Fallout 76-style model swapper for Fallout 4 (F4SE, CommonLibF4).
//
// Reads .recx 1.12 ModelSwaps own-record files from:
//   Data\Plugins\<Provider>\ModelSwaps\*.recx (plus direct subfolders one level deep)
//
// Supports block-by-block provider merging in load order (condition + swaps), base part files,
// keyword triggers (missingKeyword / hasKeyword), fitted OMOD triggers (fitted / notFitted), and
// unconditional (always) swaps across all 3D loading paths:
//   * Worn / equipped 3rd-person and 1st-person OMOD attachments
//     (BGSObjectInstanceExtra::LoadAndAttach3D, Queue3D_1/2/3, Mod::GetModelFileName)
//   * Parked Power Armor furniture & live Workbench previews (Mod::TryAttach3DRecurse)
//   * Dropped & placed world objects of any type (TESObjectREFR::Load3D + TESObjectARMO::LoadGraphics)
//   * Pip-Boy, Transfer, Barter, Container, and Workbench inventory 3D previews
//     (nsInventory3DManager::NewInventoryMenuItemLoadTask::DoRequestHandles)
//
// Binds matching models across OMOD, ARMO, WEAP, MISC, ALCH, AMMO, BOOK, KEYM, NOTE, STAT, ACTI, FURN, CONT,
// and dynamically hooks each bound form type's live TESModel::GetModel vtable slot at kGameDataReady.
// Nothing is hardcoded to any specific armor, weapon, plugin, FormID, or mesh path.

#include "F4SE/F4SE.h"
#include "RE/Fallout.h"
#include "json_min.h"

#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#ifndef NOGDI
#	define NOGDI
#endif
#include <Windows.h>
#ifdef ERROR
#	undef ERROR
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace std::literals;

namespace
{
	using Mod = RE::BGSMod::Attachment::Mod;
	using GetModel_t = const char* (*)(const RE::TESModel*);

	// ------------------------------------------------------------------ engine calls & hook targets
	// Verified against Fallout4.exe 1.11.240.0 + Address Library version-1-11-240-0.bin.

	// TESModelDB::ExistsIn (ID 2192609, RVA 0x002FC0C0)
	// Prepends "meshes\\" internally; pass model paths in TESModel::GetModel() form.
	bool ModelExistsInDB(const char* a_modelPath)
	{
		if (!a_modelPath || !*a_modelPath) {
			return false;
		}
		using func_t = bool (*)(const char*);
		static REL::Relocation<func_t> func{ REL::ID(2192609) };
		return func(a_modelPath);
	}

	// ------------------------------------------------------------------ rule model (immutable after kGameDataReady)
	enum class MatchWhen : std::uint8_t
	{
		kMissingKeyword,
		kHasKeyword,
		kFitted,
		kNotFitted,
		kAlways
	};

	const char* MatchWhenName(MatchWhen a_w) noexcept
	{
		switch (a_w) {
		case MatchWhen::kMissingKeyword: return "missingKeyword";
		case MatchWhen::kHasKeyword: return "hasKeyword";
		case MatchWhen::kFitted: return "fitted";
		case MatchWhen::kNotFitted: return "notFitted";
		case MatchWhen::kAlways: return "always";
		default: return "unknown";
		}
	}

	struct SwapDef
	{
		std::string fromNorm;
		std::string fromDisplay;
		std::string to;
		std::string toFirstPersonExplicit;
		bool        origHasFirstPerson{ false };
		bool        toHasFirstPerson{ false };
		bool        hasExplicitFirstPerson{ false };
	};

	struct CompiledRule
	{
		std::string                        id;
		std::string                        sourceSummary;
		MatchWhen                          when{ MatchWhen::kAlways };
		const RE::BGSKeyword*              keyword{ nullptr };
		const RE::BGSKeyword*              requireAttachPoint{ nullptr };
		std::int32_t                       priority{ 0 };
		std::int32_t                       providerOrder{ 0 };
		std::string                        tieBreakPathLower;
		bool                               debugLog{ false };
		std::unordered_set<RE::TESFormID>  keywordAddModIDs;
		std::unordered_set<RE::TESFormID>  keywordRemModIDs;
		std::unordered_set<RE::TESFormID>  fittedModIDs;
		std::unordered_set<RE::TESFormID>  attachPointModIDs;
		std::vector<std::string>           pluginFilterLower;
		std::unordered_set<RE::TESFormID>  formFilter;
		std::unordered_set<std::string>    formTypeFilterUpper;
		bool                               hasPluginFilter{ false };
		bool                               hasFormFilter{ false };
		bool                               hasFormTypeFilter{ false };
		std::vector<SwapDef>               swaps;
	};

	struct BoundSwap
	{
		const CompiledRule* rule{ nullptr };
		const SwapDef*      swap{ nullptr };
	};

	struct VptrHookEntry
	{
		std::uintptr_t vptr{ 0 };
		GetModel_t     orig{ nullptr };
	};

	std::atomic<bool>                                                g_ready{ false };
	bool                                                             g_hasAnyExplicitFirstPerson{ false };
	std::vector<std::unique_ptr<CompiledRule>>                       g_rules;
	std::unordered_map<const RE::TESModel*, std::vector<BoundSwap>>  g_boundTable;
	std::vector<VptrHookEntry>                                       g_vptrOriginals;

	// ------------------------------------------------------------------ telemetry counters (never silent on 0-hit)
	struct Counters
	{
		std::atomic<std::uint64_t> getModelCalls{ 0 };
		std::atomic<std::uint64_t> boundLookupsHit{ 0 };
		std::atomic<std::uint64_t> swapsApplied{ 0 };
		std::atomic<std::uint64_t> explicitFirstPersonApplied{ 0 };
		std::atomic<std::uint64_t> skippedNoContext{ 0 };
		std::atomic<std::uint64_t> skippedCondition{ 0 };
		std::atomic<std::uint64_t> skippedNoFirstPerson{ 0 };
		std::atomic<std::uint64_t> ctxLoadAttach{ 0 };
		std::atomic<std::uint64_t> ctxQueue1{ 0 };
		std::atomic<std::uint64_t> ctxQueue2{ 0 };
		std::atomic<std::uint64_t> ctxQueue3{ 0 };
		std::atomic<std::uint64_t> ctxTryAttach{ 0 };
		std::atomic<std::uint64_t> ctxRefLoad3D{ 0 };
		std::atomic<std::uint64_t> ctxArmorLoadGraphics{ 0 };
		std::atomic<std::uint64_t> ctxInvDoReq{ 0 };
		std::atomic<std::uint32_t> sampleLogBudget{ 16 };
	} g_stats;

	void LogCounters(const char* a_when)
	{
		REX::INFO(
			"[stats:{}] getModel={} boundHit={} applied={} explicit1st={} "
			"skip(noCtx={} cond={} no1st={}) "
			"ctx(loadAttach={} q1={} q2={} q3={} tryAttach={} refLoad3D={} armoGfx={} inv3D={})",
			a_when,
			g_stats.getModelCalls.load(std::memory_order_relaxed),
			g_stats.boundLookupsHit.load(std::memory_order_relaxed),
			g_stats.swapsApplied.load(std::memory_order_relaxed),
			g_stats.explicitFirstPersonApplied.load(std::memory_order_relaxed),
			g_stats.skippedNoContext.load(std::memory_order_relaxed),
			g_stats.skippedCondition.load(std::memory_order_relaxed),
			g_stats.skippedNoFirstPerson.load(std::memory_order_relaxed),
			g_stats.ctxLoadAttach.load(std::memory_order_relaxed),
			g_stats.ctxQueue1.load(std::memory_order_relaxed),
			g_stats.ctxQueue2.load(std::memory_order_relaxed),
			g_stats.ctxQueue3.load(std::memory_order_relaxed),
			g_stats.ctxTryAttach.load(std::memory_order_relaxed),
			g_stats.ctxRefLoad3D.load(std::memory_order_relaxed),
			g_stats.ctxArmorLoadGraphics.load(std::memory_order_relaxed),
			g_stats.ctxInvDoReq.load(std::memory_order_relaxed));
	}

	// ------------------------------------------------------------------ thread-local evaluation context
	struct ActiveContext
	{
		const RE::BGSObjectInstanceExtra* extra{ nullptr };
		const RE::TBO_InstanceData*       inst{ nullptr };
		const RE::TESBoundObject*         baseForm{ nullptr };
		const char*                       source{ "" };
	};

	constexpr int              kMaxCtxDepth = 16;
	thread_local ActiveContext g_tlsCtxStack[kMaxCtxDepth]{};
	thread_local int           g_tlsCtxDepth = 0;
	thread_local bool          g_tlsFirstPerson = false;

	class ScopedContext
	{
	public:
		ScopedContext(
			const RE::BGSObjectInstanceExtra* a_extra,
			const RE::TBO_InstanceData*       a_inst,
			const RE::TESBoundObject*         a_baseForm,
			const char*                       a_source) noexcept
		{
			if (g_tlsCtxDepth < kMaxCtxDepth) {
				g_tlsCtxStack[g_tlsCtxDepth] = ActiveContext{ a_extra, a_inst, a_baseForm, a_source };
				++g_tlsCtxDepth;
				pushed_ = true;
			}
		}

		~ScopedContext() noexcept
		{
			if (pushed_ && g_tlsCtxDepth > 0) {
				--g_tlsCtxDepth;
			}
		}

		ScopedContext(const ScopedContext&) = delete;
		ScopedContext& operator=(const ScopedContext&) = delete;

	private:
		bool pushed_{ false };
	};

	class ScopedFirstPerson
	{
	public:
		explicit ScopedFirstPerson(bool a_firstPerson) noexcept :
			prev_(g_tlsFirstPerson)
		{
			g_tlsFirstPerson = a_firstPerson;
		}
		~ScopedFirstPerson() noexcept { g_tlsFirstPerson = prev_; }

		ScopedFirstPerson(const ScopedFirstPerson&) = delete;
		ScopedFirstPerson& operator=(const ScopedFirstPerson&) = delete;

	private:
		bool prev_;
	};

	// ------------------------------------------------------------------ string, .recx & path helpers
	std::string ToLowerASCII(std::string_view a_sv)
	{
		return json_min::FoldASCII(a_sv);
	}

	std::string ToUpperASCII(std::string_view a_sv)
	{
		std::string out;
		out.reserve(a_sv.size());
		for (unsigned char c : a_sv) {
			if (c >= 'a' && c <= 'z') {
				out.push_back(static_cast<char>(c - 'a' + 'A'));
			} else {
				out.push_back(static_cast<char>(c));
			}
		}
		return out;
	}

	std::string_view TrimASCII(std::string_view a_sv) noexcept
	{
		while (!a_sv.empty() && (a_sv.front() == ' ' || a_sv.front() == '\t' || a_sv.front() == '\r' || a_sv.front() == '\n')) {
			a_sv.remove_prefix(1);
		}
		while (!a_sv.empty() && (a_sv.back() == ' ' || a_sv.back() == '\t' || a_sv.back() == '\r' || a_sv.back() == '\n')) {
			a_sv.remove_suffix(1);
		}
		return a_sv;
	}

	bool IsRecxNoteKey(std::string_view a_key) noexcept
	{
		return (!a_key.empty() && a_key.front() == '_') || json_min::EqualFoldASCII(a_key, "comment");
	}

	bool IsRecxModKey(std::string_view a_key) noexcept
	{
		const auto colon = a_key.find(':');
		return colon != std::string_view::npos && colon > 0;
	}

	std::size_t EditDistanceFold(std::string_view a_a, std::string_view a_b)
	{
		const std::string fa = ToLowerASCII(a_a);
		const std::string fb = ToLowerASCII(a_b);
		std::vector<std::size_t> row(fb.size() + 1);
		for (std::size_t j = 0; j <= fb.size(); ++j) {
			row[j] = j;
		}
		for (std::size_t i = 1; i <= fa.size(); ++i) {
			std::size_t prev = row[0];
			row[0] = i;
			for (std::size_t j = 1; j <= fb.size(); ++j) {
				const std::size_t cur = row[j];
				const std::size_t cost = (fa[i - 1] == fb[j - 1]) ? 0u : 1u;
				row[j] = std::min({ row[j] + 1, row[j - 1] + 1, prev + cost });
				prev = cur;
			}
		}
		return row.back();
	}

	std::string SuggestKey(std::string_view a_key, const std::vector<std::string_view>& a_known)
	{
		std::vector<std::string_view> sorted = a_known;
		std::sort(sorted.begin(), sorted.end());
		std::size_t      bestDist = 3;
		std::string_view bestName;
		for (const auto cand : sorted) {
			const auto d = EditDistanceFold(a_key, cand);
			if (d <= 2 && d < bestDist) {
				bestDist = d;
				bestName = cand;
			}
		}
		return std::string(bestName);
	}

	void WarnUnknownKey(
		std::string_view                     a_file,
		std::string_view                     a_at,
		std::string_view                     a_key,
		const std::vector<std::string_view>& a_known)
	{
		const auto sug = SuggestKey(a_key, a_known);
		if (!sug.empty()) {
			REX::WARN("[recx] {} {}: unknown key '{}' - did you mean '{}'?", a_file, a_at, a_key, sug);
		} else {
			REX::WARN("[recx] {} {}: unknown key '{}'", a_file, a_at, a_key);
		}
	}

	void WarnDuplicateKeys(const json_min::Value& a_val, std::string_view a_file, const std::string& a_at)
	{
		if (a_val.IsObject()) {
			const auto& obj = a_val.AsObject();
			for (const auto& dup : obj.dupKeys) {
				REX::WARN("[recx] {} {}: duplicate key '{}' (first wins)", a_file, a_at.empty() ? "/" : a_at, dup);
			}
			for (const auto& [k, v] : obj.members) {
				WarnDuplicateKeys(v, a_file, a_at + "/" + k);
			}
		} else if (a_val.IsArray()) {
			const auto& arr = a_val.AsArray();
			for (std::size_t i = 0; i < arr.size(); ++i) {
				WarnDuplicateKeys(arr[i], a_file, a_at + "/" + std::to_string(i));
			}
		}
	}

	bool EndsWithPluginExt(std::string_view a_name) noexcept
	{
		if (a_name.size() <= 4) {
			return false;
		}
		const auto ext = a_name.substr(a_name.size() - 4);
		return json_min::EqualFoldASCII(ext, ".esm") ||
			   json_min::EqualFoldASCII(ext, ".esp") ||
			   json_min::EqualFoldASCII(ext, ".esl");
	}

	bool IsValidPluginFilename(std::string_view a_raw) noexcept
	{
		const auto s = TrimASCII(a_raw);
		if (!EndsWithPluginExt(s)) {
			return false;
		}
		for (char c : s) {
			if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
				return false;
			}
		}
		return true;
	}

	bool IsMeshPath(std::string_view a_raw) noexcept
	{
		const auto s = TrimASCII(a_raw);
		return s.size() > 4 && json_min::EqualFoldASCII(s.substr(s.size() - 4), ".nif");
	}

	std::string CleanModelPath(std::string_view a_raw)
	{
		const auto  trimmed = TrimASCII(a_raw);
		std::string s;
		s.reserve(trimmed.size());
		for (char c : trimmed) {
			s.push_back(c == '/' ? '\\' : c);
		}
		while (!s.empty() && s.front() == '\\') {
			s.erase(s.begin());
		}
		if (s.size() >= 7 && json_min::EqualFoldASCII(std::string_view(s).substr(0, 7), "meshes\\")) {
			s.erase(0, 7);
		}
		return s;
	}

	std::string NormalizeModelPath(std::string_view a_raw)
	{
		return ToLowerASCII(CleanModelPath(a_raw));
	}

	std::string InsertFirstPersonSuffix(std::string_view a_modelPath)
	{
		const std::size_t dot = a_modelPath.rfind('.');
		const std::size_t slash = a_modelPath.rfind('\\');
		if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) {
			return std::string(a_modelPath) + "_1st";
		}
		std::string out;
		out.reserve(a_modelPath.size() + 4);
		out.append(a_modelPath.substr(0, dot));
		out.append("_1st");
		out.append(a_modelPath.substr(dot));
		return out;
	}

	struct RecxFormRef
	{
		std::string   plugin;
		RE::TESFormID localID{ 0 };
	};

	// .recx form ref law: "Plugin.ext|0xLOCALID" (1-8 hex digits) or "Plugin.ext|DECIMAL" (leading zeros never octal).
	bool ParseRecxFormRef(std::string_view a_spec, RecxFormRef& a_out)
	{
		const std::size_t bar = a_spec.find('|');
		if (bar == std::string_view::npos) {
			return false;
		}
		const auto plug = TrimASCII(a_spec.substr(0, bar));
		const auto num = TrimASCII(a_spec.substr(bar + 1));
		if (plug.empty() || num.empty() || !EndsWithPluginExt(plug)) {
			return false;
		}
		if (plug.find('|') != std::string_view::npos) {
			return false;
		}
		std::uint64_t val = 0;
		if (num.size() >= 2 && num[0] == '0' && (num[1] == 'x' || num[1] == 'X')) {
			const auto hex = num.substr(2);
			if (hex.empty() || hex.size() > 8) {
				return false;
			}
			const auto [ptr, ec] = std::from_chars(hex.data(), hex.data() + hex.size(), val, 16);
			if (ec != std::errc{} || ptr != hex.data() + hex.size()) {
				return false;
			}
		} else {
			for (char c : num) {
				if (c < '0' || c > '9') {
					return false;
				}
			}
			const auto [ptr, ec] = std::from_chars(num.data(), num.data() + num.size(), val, 10);
			if (ec != std::errc{} || ptr != num.data() + num.size()) {
				return false;
			}
		}
		if (val > 0xFFFFFFFFu) {
			return false;
		}
		a_out.plugin = std::string(plug);
		a_out.localID = static_cast<RE::TESFormID>(val);
		return true;
	}

	RE::TESFormID ResolveRecxFormID(RE::TESDataHandler* a_dh, const RecxFormRef& a_ref)
	{
		if (!a_dh || a_ref.plugin.empty()) {
			return 0;
		}
		const auto* file = a_dh->LookupModByName(a_ref.plugin);
		if (!file || !file->IsActive()) {
			return 0;
		}
		if (file->IsLight()) {
			if (a_ref.localID > 0x00000FFFu) {
				REX::WARN(
					"[recx] form ref '{}|0x{:08X}' exceeds light-plugin local ID range (0x000..0xFFF)",
					a_ref.plugin,
					a_ref.localID);
				return 0;
			}
			return (static_cast<RE::TESFormID>(0xFEu) << 24) |
				   (static_cast<RE::TESFormID>(file->GetSmallFileCompileIndex()) << 12) |
				   (a_ref.localID & 0x00000FFFu);
		}
		if (a_ref.localID > 0x00FFFFFFu) {
			REX::WARN(
				"[recx] form ref '{}|0x{:08X}' exceeds full-plugin local ID range (0x000000..0xFFFFFF)",
				a_ref.plugin,
				a_ref.localID);
			return 0;
		}
		return (static_cast<RE::TESFormID>(file->GetCompileIndex()) << 24) |
			   (a_ref.localID & 0x00FFFFFFu);
	}

	template <class T>
	T* ResolveRecxForm(RE::TESDataHandler* a_dh, const RecxFormRef& a_ref)
	{
		const auto fid = ResolveRecxFormID(a_dh, a_ref);
		if (fid == 0) {
			return nullptr;
		}
		auto* form = RE::TESForm::GetFormByID(fid);
		return (form && form->Is(T::FORM_ID)) ? form->As<T>() : nullptr;
	}

	bool MatchesPluginFilter(const RE::TESForm* a_form, const std::vector<std::string>& a_pluginsLower)
	{
		if (a_pluginsLower.empty()) {
			return true;
		}
		if (!a_form) {
			return false;
		}
		auto checkFile = [&](const RE::TESFile* a_file) {
			if (!a_file || !a_file->filename[0]) {
				return false;
			}
			const auto fn = ToLowerASCII(a_file->filename);
			for (const auto& wanted : a_pluginsLower) {
				if (fn == wanted) {
					return true;
				}
			}
			return false;
		};
		return checkFile(a_form->GetFile(-1)) || checkFile(a_form->GetFile(0));
	}

	bool BaseFormHasKeyword(const RE::TESBoundObject* a_form, const RE::BGSKeyword* a_kw) noexcept
	{
		if (!a_form || !a_kw) {
			return false;
		}
		switch (a_form->GetFormType()) {
		case RE::ENUM_FORM_ID::kARMO:
			return static_cast<const RE::TESObjectARMO*>(a_form)->HasKeyword(a_kw);
		case RE::ENUM_FORM_ID::kWEAP:
			return static_cast<const RE::TESObjectWEAP*>(a_form)->HasKeyword(a_kw);
		case RE::ENUM_FORM_ID::kMISC:
			return static_cast<const RE::TESObjectMISC*>(a_form)->HasKeyword(a_kw);
		case RE::ENUM_FORM_ID::kKEYM:
			return static_cast<const RE::TESKey*>(a_form)->HasKeyword(a_kw);
		case RE::ENUM_FORM_ID::kALCH:
			return static_cast<const RE::AlchemyItem*>(a_form)->HasKeyword(a_kw);
		case RE::ENUM_FORM_ID::kAMMO:
			return static_cast<const RE::TESAmmo*>(a_form)->HasKeyword(a_kw);
		case RE::ENUM_FORM_ID::kBOOK:
			return static_cast<const RE::TESObjectBOOK*>(a_form)->HasKeyword(a_kw);
		case RE::ENUM_FORM_ID::kACTI:
			return static_cast<const RE::TESObjectACTI*>(a_form)->HasKeyword(a_kw);
		case RE::ENUM_FORM_ID::kFURN:
			return static_cast<const RE::TESFurniture*>(a_form)->HasKeyword(a_kw);
		case RE::ENUM_FORM_ID::kCONT:
			return static_cast<const RE::TESObjectCONT*>(a_form)->HasKeyword(a_kw);
		default:
			return false;
		}
	}

	// ------------------------------------------------------------------ rule evaluation
	bool EvaluateRule(const CompiledRule& a_rule, const ActiveContext& a_ctx, bool& a_outTriggerState) noexcept
	{
		if (a_rule.requireAttachPoint) {
			bool hasAttachSlot = false;
			if (a_ctx.extra && a_ctx.extra->values) {
				for (const auto& idx : a_ctx.extra->GetIndexData()) {
					if (idx.disabled == 0 && a_rule.attachPointModIDs.contains(idx.objectID)) {
						hasAttachSlot = true;
						break;
					}
				}
			}
			if (!hasAttachSlot) {
				a_outTriggerState = false;
				return false;
			}
		}

		if (a_rule.when == MatchWhen::kAlways) {
			a_outTriggerState = true;
			return true;
		}

		if (a_rule.when == MatchWhen::kFitted || a_rule.when == MatchWhen::kNotFitted) {
			bool hasFittedMod = false;
			if (a_ctx.extra && a_ctx.extra->values) {
				for (const auto& idx : a_ctx.extra->GetIndexData()) {
					if (idx.disabled == 0 && a_rule.fittedModIDs.contains(idx.objectID)) {
						hasFittedMod = true;
						break;
					}
				}
			}
			a_outTriggerState = hasFittedMod;
			return (a_rule.when == MatchWhen::kFitted) ? hasFittedMod : !hasFittedMod;
		}

		bool hasKeyword = false;
		if (a_ctx.inst) {
			// Authoritative merged keyword set (works safely across ARMO, WEAP, and any TBO_InstanceData subclass).
			if (const auto* kwForm = a_ctx.inst->GetKeywordData()) {
				hasKeyword = kwForm->HasKeyword(a_rule.keyword);
			}
		} else {
			// Fallback when only BGSObjectInstanceExtra and/or base TESBoundObject is available (e.g. Queue3D_*).
			if (a_ctx.baseForm) {
				hasKeyword = BaseFormHasKeyword(a_ctx.baseForm, a_rule.keyword);
			}
			if (a_ctx.extra && a_ctx.extra->values) {
				bool addedByMod = false;
				bool removedByMod = false;
				for (const auto& idx : a_ctx.extra->GetIndexData()) {
					if (idx.disabled != 0) {
						continue;
					}
					if (a_rule.keywordAddModIDs.contains(idx.objectID)) {
						addedByMod = true;
					}
					if (a_rule.keywordRemModIDs.contains(idx.objectID)) {
						removedByMod = true;
					}
				}
				if (addedByMod) {
					hasKeyword = true;
				} else if (removedByMod) {
					hasKeyword = false;
				}
			}
		}

		a_outTriggerState = hasKeyword;
		return (a_rule.when == MatchWhen::kMissingKeyword) ? !hasKeyword : hasKeyword;
	}

	const BoundSwap* SelectSwap(const RE::TESModel* a_model, bool a_forFirstPerson, bool& a_outTriggerState) noexcept
	{
		if (!g_ready.load(std::memory_order_acquire) || !a_model) {
			return nullptr;
		}
		const auto it = g_boundTable.find(a_model);
		if (it == g_boundTable.end()) {
			return nullptr;
		}
		g_stats.boundLookupsHit.fetch_add(1, std::memory_order_relaxed);
		if (g_tlsCtxDepth <= 0) {
			g_stats.skippedNoContext.fetch_add(1, std::memory_order_relaxed);
			return nullptr;
		}

		const auto& ctx = g_tlsCtxStack[g_tlsCtxDepth - 1];
		bool        matchedAnyCondition = false;
		for (const auto& bound : it->second) {
			bool trig = false;
			if (!EvaluateRule(*bound.rule, ctx, trig)) {
				continue;
			}
			matchedAnyCondition = true;
			// 1st-person guard: never redirect a model that has a rigged _1st mesh to a target lacking one
			// (prevents loading unrigged 3rd-person limb meshes in 1st person).
			if (a_forFirstPerson &&
				bound.swap->origHasFirstPerson &&
				!bound.swap->toHasFirstPerson &&
				!bound.swap->hasExplicitFirstPerson) {
				g_stats.skippedNoFirstPerson.fetch_add(1, std::memory_order_relaxed);
				continue;
			}
			a_outTriggerState = trig;
			return &bound;
		}

		if (!matchedAnyCondition) {
			g_stats.skippedCondition.fetch_add(1, std::memory_order_relaxed);
		}
		return nullptr;
	}

	void MaybeLogSwap(const BoundSwap& a_bound, const char* a_chosenPath, bool a_firstPerson, bool a_trig)
	{
		bool shouldLog = a_bound.rule->debugLog;
		if (!shouldLog) {
			auto budget = g_stats.sampleLogBudget.load(std::memory_order_relaxed);
			while (budget > 0) {
				if (g_stats.sampleLogBudget.compare_exchange_weak(budget, budget - 1, std::memory_order_relaxed)) {
					shouldLog = true;
					break;
				}
			}
		}
		if (shouldLog) {
			const auto& ctx = g_tlsCtxStack[g_tlsCtxDepth - 1];
			REX::INFO(
				"swap [{}] modelSwap='{}' when={} 1st={} state={} '{}' -> '{}'",
				ctx.source,
				a_bound.rule->id,
				MatchWhenName(a_bound.rule->when),
				a_firstPerson,
				a_trig,
				a_bound.swap->fromDisplay,
				a_chosenPath);
		}
	}

	// ------------------------------------------------------------------ unified TESModel::GetModel hook
	// Installed dynamically at kGameDataReady onto slot 7 of every unique live vtable owning a bound TESModel.
	const char* HookTESModelGetModel(const RE::TESModel* a_self)
	{
		g_stats.getModelCalls.fetch_add(1, std::memory_order_relaxed);
		bool trig = false;
		if (const auto* bound = SelectSwap(a_self, g_tlsFirstPerson, trig)) {
			g_stats.swapsApplied.fetch_add(1, std::memory_order_relaxed);
			MaybeLogSwap(*bound, bound->swap->to.c_str(), g_tlsFirstPerson, trig);
			return bound->swap->to.c_str();
		}
		if (a_self) {
			const auto vptr = *reinterpret_cast<const std::uintptr_t*>(a_self);
			for (const auto& entry : g_vptrOriginals) {
				if (entry.vptr == vptr) {
					return entry.orig(a_self);
				}
			}
			return a_self->model.c_str();
		}
		return "";
	}

	// ------------------------------------------------------------------ hooks: vtable overrides
	// TESObjectREFR::Load3D (vtable[0] slot 0x86, ID 179707, RVA 0x0050AF40)
	using RefLoad3D_t = RE::NiAVObject* (*)(RE::TESObjectREFR*, bool);
	RefLoad3D_t g_origRefLoad3D{ nullptr };

	RE::NiAVObject* HookRefLoad3D(RE::TESObjectREFR* a_self, bool a_backgroundLoading)
	{
		const RE::BGSObjectInstanceExtra* extra = nullptr;
		const RE::TBO_InstanceData*       inst = nullptr;
		const RE::TESBoundObject*         baseForm = nullptr;
		if (a_self) {
			baseForm = a_self->GetObjectReference();
			if (a_self->extraList) {
				extra = a_self->extraList->GetByType<RE::BGSObjectInstanceExtra>();
				if (const auto* exInst = a_self->extraList->GetByType<RE::ExtraInstanceData>()) {
					inst = exInst->data.get();
				}
			}
		}
		g_stats.ctxRefLoad3D.fetch_add(1, std::memory_order_relaxed);
		ScopedContext ctx{ extra, inst, baseForm, "RefLoad3D" };
		return g_origRefLoad3D(a_self, a_backgroundLoading);
	}

	// TESObjectARMO::LoadGraphics (vtable[0] slot 0x55, ID 99317, RVA 0x00456C10)
	using LoadGraphics_t = RE::NiAVObject* (*)(RE::TESObjectARMO*, RE::TESObjectREFR*);
	LoadGraphics_t g_origArmorLoadGraphics{ nullptr };

	RE::NiAVObject* HookArmorLoadGraphics(RE::TESObjectARMO* a_self, RE::TESObjectREFR* a_ref)
	{
		const RE::BGSObjectInstanceExtra* extra = nullptr;
		const RE::TBO_InstanceData*       inst = nullptr;
		if (a_ref && a_ref->extraList) {
			extra = a_ref->extraList->GetByType<RE::BGSObjectInstanceExtra>();
			if (const auto* exInst = a_ref->extraList->GetByType<RE::ExtraInstanceData>()) {
				inst = exInst->data.get();
			}
		}
		g_stats.ctxArmorLoadGraphics.fetch_add(1, std::memory_order_relaxed);
		ScopedContext ctx{ extra, inst, a_self, "ArmorLoadGraphics" };
		return g_origArmorLoadGraphics(a_self, a_ref);
	}

	// nsInventory3DManager::NewInventoryMenuItemLoadTask::DoRequestHandles (vtable[0] slot 15, ID 46059, RVA 0x010600A0)
	// Verified 1.11.240 offsets: +0xD8 = TESBoundObject*, +0xE0 = TESObjectREFR* (tempRef).
	using DoRequestHandles_t = std::uintptr_t (*)(void*);
	DoRequestHandles_t g_origInvDoRequestHandles{ nullptr };

	std::uintptr_t HookInvDoRequestHandles(void* a_task)
	{
		const RE::TESBoundObject*         boundObj = nullptr;
		const RE::BGSObjectInstanceExtra* extra = nullptr;
		const RE::TBO_InstanceData*       inst = nullptr;
		if (a_task) {
			const auto base = reinterpret_cast<std::uintptr_t>(a_task);
			boundObj = *reinterpret_cast<RE::TESBoundObject* const*>(base + 0xD8);
			auto* tempRef = *reinterpret_cast<RE::TESObjectREFR* const*>(base + 0xE0);
			if (tempRef && tempRef->extraList) {
				extra = tempRef->extraList->GetByType<RE::BGSObjectInstanceExtra>();
				if (const auto* exInst = tempRef->extraList->GetByType<RE::ExtraInstanceData>()) {
					inst = exInst->data.get();
				}
			}
		}
		g_stats.ctxInvDoReq.fetch_add(1, std::memory_order_relaxed);
		ScopedContext ctx{ extra, inst, boundObj, "Inventory3D" };
		return g_origInvDoRequestHandles(a_task);
	}

	// ------------------------------------------------------------------ hooks: non-virtual detours
	// BGSObjectInstanceExtra::LoadAndAttach3D (ID 2189024, RVA 0x00247F90)
	using LoadAndAttach3D_t = std::uint32_t (*)(
		const RE::BGSObjectInstanceExtra*,
		RE::NiNode*,
		const void*,
		RE::TESObjectREFR*,
		void*,
		bool,
		const RE::TBO_InstanceData*,
		bool);
	LoadAndAttach3D_t g_origLoadAndAttach3D{ nullptr };

	void InheritContextForExtra(
		const RE::BGSObjectInstanceExtra* a_self,
		const RE::TBO_InstanceData*&      a_inst,
		const RE::TESBoundObject*&        a_baseForm) noexcept
	{
		if (g_tlsCtxDepth > 0 && a_self) {
			const auto& outer = g_tlsCtxStack[g_tlsCtxDepth - 1];
			if (outer.extra == a_self) {
				if (!a_inst) {
					a_inst = outer.inst;
				}
				if (!a_baseForm) {
					a_baseForm = outer.baseForm;
				}
			}
		}
	}

	std::uint32_t HookLoadAndAttach3D(
		const RE::BGSObjectInstanceExtra* a_self,
		RE::NiNode*                       a_parent,
		const void*                       a_args,
		RE::TESObjectREFR*                a_ownerRef,
		void*                             a_handleList,
		bool                              a_firstPerson,
		const RE::TBO_InstanceData*       a_overrideInstanceData,
		bool                              a_forceHiResLOD)
	{
		g_stats.ctxLoadAttach.fetch_add(1, std::memory_order_relaxed);
		const RE::TBO_InstanceData* inst = a_overrideInstanceData;
		const RE::TESBoundObject*   baseForm = nullptr;
		InheritContextForExtra(a_self, inst, baseForm);
		if ((!inst || !baseForm) && a_self && a_ownerRef && a_ownerRef->extraList &&
			a_ownerRef->extraList->GetByType<RE::BGSObjectInstanceExtra>() == a_self) {
			if (!baseForm) {
				baseForm = a_ownerRef->GetObjectReference();
			}
			if (!inst) {
				if (const auto* exInst = a_ownerRef->extraList->GetByType<RE::ExtraInstanceData>()) {
					inst = exInst->data.get();
				}
			}
		}
		ScopedContext ctx{ a_self, inst, baseForm, "LoadAndAttach3D" };
		return g_origLoadAndAttach3D(
			a_self,
			a_parent,
			a_args,
			a_ownerRef,
			a_handleList,
			a_firstPerson,
			a_overrideInstanceData,
			a_forceHiResLOD);
	}

	// BGSObjectInstanceExtra::Queue3D_1 (ID 2189020, RVA 0x00247A00)
	using Queue3D_1_t = std::uint32_t (*)(const RE::BGSObjectInstanceExtra*, void*, void*, bool);
	Queue3D_1_t g_origQueue3D_1{ nullptr };

	std::uint32_t HookQueue3D_1(const RE::BGSObjectInstanceExtra* a_self, void* a_arg2, void* a_arg3, bool a_arg4)
	{
		g_stats.ctxQueue1.fetch_add(1, std::memory_order_relaxed);
		const RE::TBO_InstanceData* inst = nullptr;
		const RE::TESBoundObject*   baseForm = nullptr;
		InheritContextForExtra(a_self, inst, baseForm);
		ScopedContext ctx{ a_self, inst, baseForm, "Queue3D_1" };
		return g_origQueue3D_1(a_self, a_arg2, a_arg3, a_arg4);
	}

	// BGSObjectInstanceExtra::Queue3D_2 (ID 2189021, RVA 0x00247AF0)
	using Queue3D_2_t = std::uint32_t (*)(const RE::BGSObjectInstanceExtra*, const void*);
	Queue3D_2_t g_origQueue3D_2{ nullptr };

	std::uint32_t HookQueue3D_2(const RE::BGSObjectInstanceExtra* a_self, const void* a_arg2)
	{
		g_stats.ctxQueue2.fetch_add(1, std::memory_order_relaxed);
		const RE::TBO_InstanceData* inst = nullptr;
		const RE::TESBoundObject*   baseForm = nullptr;
		InheritContextForExtra(a_self, inst, baseForm);
		ScopedContext ctx{ a_self, inst, baseForm, "Queue3D_2" };
		return g_origQueue3D_2(a_self, a_arg2);
	}

	// BGSObjectInstanceExtra::Queue3D_3 (ID 2189022, RVA 0x00247BE0)
	using Queue3D_3_t = std::uint32_t (*)(const RE::BGSObjectInstanceExtra*, void*, void*, bool);
	Queue3D_3_t g_origQueue3D_3{ nullptr };

	std::uint32_t HookQueue3D_3(const RE::BGSObjectInstanceExtra* a_self, void* a_arg2, void* a_arg3, bool a_arg4)
	{
		g_stats.ctxQueue3.fetch_add(1, std::memory_order_relaxed);
		const RE::TBO_InstanceData* inst = nullptr;
		const RE::TESBoundObject*   baseForm = nullptr;
		InheritContextForExtra(a_self, inst, baseForm);
		ScopedContext ctx{ a_self, inst, baseForm, "Queue3D_3" };
		return g_origQueue3D_3(a_self, a_arg2, a_arg3, a_arg4);
	}

	// BGSMod::Attachment::Mod::GetModelFileName (ID 2197516, RVA 0x004336A0)
	using GetModelFileName_t = bool (*)(const Mod*, bool, char*, std::uint32_t);
	GetModelFileName_t g_origGetModelFileName{ nullptr };

	bool HookGetModelFileName(const Mod* a_self, bool a_firstPerson, char* a_outBuf, std::uint32_t a_bufSize)
	{
		ScopedFirstPerson fp{ a_firstPerson };
		if (a_firstPerson && g_hasAnyExplicitFirstPerson && a_self && a_outBuf && a_bufSize > 0) {
			bool trig = false;
			if (const auto* bound = SelectSwap(static_cast<const RE::TESModel*>(a_self), true, trig)) {
				if (bound->swap->hasExplicitFirstPerson &&
					bound->swap->toFirstPersonExplicit.size() + 1 <= a_bufSize) {
					std::memcpy(
						a_outBuf,
						bound->swap->toFirstPersonExplicit.c_str(),
						bound->swap->toFirstPersonExplicit.size() + 1);
					g_stats.swapsApplied.fetch_add(1, std::memory_order_relaxed);
					g_stats.explicitFirstPersonApplied.fetch_add(1, std::memory_order_relaxed);
					MaybeLogSwap(*bound, a_outBuf, true, trig);
					return true;
				}
			}
		}
		return g_origGetModelFileName(a_self, a_firstPerson, a_outBuf, a_bufSize);
	}

	// BGSMod::Attachment::Mod::TryAttach3DRecurse (ID 2197531, RVA 0x004350D0)
	using TryAttach3DRecurse_t = bool (*)(const Mod*, RE::NiNode*, const char*, const RE::TBO_InstanceData*);
	TryAttach3DRecurse_t g_origTryAttach3DRecurse{ nullptr };

	bool HookTryAttach3DRecurse(
		const Mod*                  a_self,
		RE::NiNode*                 a_root,
		const char*                 a_suffix,
		const RE::TBO_InstanceData* a_baseInstanceData)
	{
		g_stats.ctxTryAttach.fetch_add(1, std::memory_order_relaxed);
		const RE::BGSObjectInstanceExtra* outerExtra = nullptr;
		const RE::TBO_InstanceData*       outerInst = nullptr;
		const RE::TESBoundObject*         outerBase = nullptr;
		if (g_tlsCtxDepth > 0) {
			outerExtra = g_tlsCtxStack[g_tlsCtxDepth - 1].extra;
			outerInst = g_tlsCtxStack[g_tlsCtxDepth - 1].inst;
			outerBase = g_tlsCtxStack[g_tlsCtxDepth - 1].baseForm;
		}
		const RE::TBO_InstanceData* chosenInst = a_baseInstanceData ? a_baseInstanceData : outerInst;
		ScopedContext ctx{ outerExtra, chosenInst, outerBase, "TryAttach3D" };
		return g_origTryAttach3DRecurse(a_self, a_root, a_suffix, a_baseInstanceData);
	}

	// ------------------------------------------------------------------ safe prologue-checked detour installer
	template <class Fn, std::size_t N>
	bool InstallDetour(
		const char*                        a_name,
		std::uint64_t                      a_addressID,
		const std::array<std::uint8_t, N>& a_expectedPrologue,
		Fn                                 a_hookFn,
		Fn&                                a_origOut)
	{
		static_assert(N >= 14, "detour requires at least 14 stolen bytes for FF 25 absolute jmp");
		REL::Relocation<std::uintptr_t> target{ REL::ID(a_addressID) };
		const auto                      addr = target.address();
		const auto*                     bytes = reinterpret_cast<const std::uint8_t*>(addr);

		if (std::memcmp(bytes, a_expectedPrologue.data(), N) != 0) {
			REX::ERROR(
				"detour '{}' (ID {}) prologue mismatch at {:X}: got {:02X} {:02X} {:02X} {:02X}, expected {:02X} {:02X} {:02X} {:02X} - skipped",
				a_name,
				a_addressID,
				addr,
				bytes[0], bytes[1], bytes[2], bytes[3],
				a_expectedPrologue[0], a_expectedPrologue[1], a_expectedPrologue[2], a_expectedPrologue[3]);
			return false;
		}

		auto& tramp = REL::GetTrampoline();
		auto* stub = static_cast<std::uint8_t*>(tramp.allocate(N + 14));
		std::memcpy(stub, bytes, N);
		stub[N + 0] = 0xFF;
		stub[N + 1] = 0x25;
		std::uint32_t zero = 0;
		std::memcpy(stub + N + 2, &zero, 4);
		const std::uintptr_t retAddr = addr + N;
		std::memcpy(stub + N + 6, &retAddr, 8);
		a_origOut = reinterpret_cast<Fn>(stub);

		std::array<std::uint8_t, N> patch{};
		patch.fill(0x90);  // NOP pad any trailing stolen bytes past 14
		patch[0] = 0xFF;
		patch[1] = 0x25;
		std::memcpy(patch.data() + 2, &zero, 4);
		const std::uintptr_t hookAddr = reinterpret_cast<std::uintptr_t>(a_hookFn);
		std::memcpy(patch.data() + 6, &hookAddr, 8);
		REL::WriteSafeData(addr, patch);

		REX::INFO("installed detour '{}' (ID {}, {} stolen bytes)", a_name, a_addressID, N);
		return true;
	}

	bool InstallEarlyHooks()
	{
		// Context-entry vtable hooks (TESModel::GetModel vtables are hooked dynamically at kGameDataReady)
		{
			REL::Relocation<std::uintptr_t> vtRefr{ RE::VTABLE::TESObjectREFR[0] };
			g_origRefLoad3D = reinterpret_cast<RefLoad3D_t>(vtRefr.write_vfunc(0x86, &HookRefLoad3D));
			REX::INFO("hooked TESObjectREFR::Load3D (vtable[0] slot 0x86)");

			REL::Relocation<std::uintptr_t> vtArmo{ RE::VTABLE::TESObjectARMO[0] };
			g_origArmorLoadGraphics = reinterpret_cast<LoadGraphics_t>(vtArmo.write_vfunc(0x55, &HookArmorLoadGraphics));
			REX::INFO("hooked TESObjectARMO::LoadGraphics (vtable[0] slot 0x55)");

			REL::Relocation<std::uintptr_t> vtInvTask{ RE::VTABLE::nsInventory3DManager__NewInventoryMenuItemLoadTask[0] };
			g_origInvDoRequestHandles = reinterpret_cast<DoRequestHandles_t>(vtInvTask.write_vfunc(15, &HookInvDoRequestHandles));
			REX::INFO("hooked NewInventoryMenuItemLoadTask::DoRequestHandles (vtable[0] slot 15)");
		}

		// 6 non-virtual detours (all verified zero RIP-relative instructions in stolen prologues on 1.11.240.0)
		bool ok = true;
		ok &= InstallDetour(
			"BGSObjectInstanceExtra::LoadAndAttach3D",
			2189024,
			std::array<std::uint8_t, 16>{ 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x70, 0x20, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57 },
			&HookLoadAndAttach3D,
			g_origLoadAndAttach3D);

		ok &= InstallDetour(
			"BGSObjectInstanceExtra::Queue3D_1",
			2189020,
			std::array<std::uint8_t, 15>{ 0x44, 0x88, 0x4C, 0x24, 0x20, 0x55, 0x56, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x41, 0x18 },
			&HookQueue3D_1,
			g_origQueue3D_1);

		ok &= InstallDetour(
			"BGSObjectInstanceExtra::Queue3D_2",
			2189021,
			std::array<std::uint8_t, 15>{ 0x40, 0x55, 0x56, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x41, 0x18, 0x48, 0x8B, 0x72, 0x08 },
			&HookQueue3D_2,
			g_origQueue3D_2);

		ok &= InstallDetour(
			"BGSObjectInstanceExtra::Queue3D_3",
			2189022,
			std::array<std::uint8_t, 15>{ 0x44, 0x88, 0x4C, 0x24, 0x20, 0x55, 0x56, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x41, 0x18 },
			&HookQueue3D_3,
			g_origQueue3D_3);

		ok &= InstallDetour(
			"BGSMod::Attachment::Mod::GetModelFileName",
			2197516,
			std::array<std::uint8_t, 18>{ 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x70, 0x20, 0x55, 0x57, 0x41, 0x57, 0x48, 0x8D, 0xA8, 0x58, 0xFD, 0xFF, 0xFF },
			&HookGetModelFileName,
			g_origGetModelFileName);

		ok &= InstallDetour(
			"BGSMod::Attachment::Mod::TryAttach3DRecurse",
			2197531,
			std::array<std::uint8_t, 15>{ 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x70, 0x20, 0x55, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57 },
			&HookTryAttach3DRecurse,
			g_origTryAttach3DRecurse);

		return ok;
	}

	// ------------------------------------------------------------------ .recx ModelSwaps loader
	std::filesystem::path FindPluginsDirectory()
	{
		namespace fs = std::filesystem;
		fs::path        rel = fs::path("Data") / "Plugins";
		std::error_code ec;
		if (fs::exists(rel, ec) && fs::is_directory(rel, ec)) {
			return rel;
		}
		wchar_t exeBuf[MAX_PATH]{};
		if (GetModuleFileNameW(nullptr, exeBuf, MAX_PATH) > 0) {
			fs::path beside = fs::path(exeBuf).parent_path() / "Data" / "Plugins";
			if (fs::exists(beside, ec) && fs::is_directory(beside, ec)) {
				return beside;
			}
		}
		return rel;
	}

	std::optional<std::filesystem::path> FindChildCaseFree(
		const std::filesystem::path& a_dir,
		std::string_view             a_name)
	{
		namespace fs = std::filesystem;
		std::error_code ec;
		if (!fs::is_directory(a_dir, ec)) {
			return std::nullopt;
		}
		std::vector<fs::path> entries;
		for (const auto& e : fs::directory_iterator(a_dir, ec)) {
			entries.push_back(e.path());
		}
		std::sort(entries.begin(), entries.end(), [](const fs::path& a_l, const fs::path& a_r) {
			return ToLowerASCII(a_l.filename().string()) < ToLowerASCII(a_r.filename().string());
		});
		for (const auto& p : entries) {
			if (json_min::EqualFoldASCII(p.filename().string(), a_name)) {
				return p;
			}
		}
		return std::nullopt;
	}

	json_min::Value DeepMergeObjects(const json_min::Value& a_under, const json_min::Value& a_over)
	{
		if (!a_under.IsObject() || !a_over.IsObject()) {
			return a_over;
		}
		json_min::Value out = a_under;
		auto&           outObj = out.AsObjectMut();
		for (const auto& [k, v] : a_over.AsObject().members) {
			if (auto* existing = outObj.FindMutCI(k); existing && existing->IsObject() && v.IsObject()) {
				*existing = DeepMergeObjects(*existing, v);
			} else {
				outObj.SetOrReplaceCI(k, v);
			}
		}
		return out;
	}

	// .recx 1.8 `base`: merge part files beside the file, then in ModelSwaps\Parts\<name>.recx (depth <= 8).
	json_min::Value ExpandBaseParts(
		const json_min::Value&             a_entry,
		const std::filesystem::path&       a_filePath,
		const std::filesystem::path&       a_catDir,
		std::string_view                   a_relFile,
		std::string_view                   a_at,
		int                                a_depth,
		std::unordered_set<std::string>&   a_seen)
	{
		if (!a_entry.IsObject()) {
			return a_entry;
		}
		const auto* basePair = a_entry.FindEntryCI("base");
		if (!basePair) {
			return a_entry;
		}

		std::vector<std::string> names;
		if (basePair->second.IsString()) {
			names.push_back(basePair->second.AsString());
		} else if (basePair->second.IsArray()) {
			for (const auto& item : basePair->second.AsArray()) {
				if (item.IsString() && !item.AsString().empty()) {
					names.push_back(item.AsString());
				} else {
					REX::WARN("[recx] {} {}: base entry not-path", a_relFile, a_at);
				}
			}
		} else {
			REX::WARN("[recx] {} {}: base not-path", a_relFile, a_at);
		}

		json_min::Value under;
		under.data = json_min::Value::Object{};

		for (const auto& rawName : names) {
			if (rawName.empty()) {
				REX::WARN("[recx] {} {}: base not-path", a_relFile, a_at);
				continue;
			}
			const std::string wantFile = rawName + ".recx";
			std::optional<std::filesystem::path> found = FindChildCaseFree(a_filePath.parent_path(), wantFile);
			if (!found) {
				if (auto partsDir = FindChildCaseFree(a_catDir, "Parts")) {
					found = FindChildCaseFree(*partsDir, wantFile);
				}
			}
			if (!found) {
				REX::WARN("[recx] {} {}: base '{}' not-found", a_relFile, a_at, rawName);
				continue;
			}
			std::error_code ec;
			const auto      normAbs = ToLowerASCII(std::filesystem::weakly_canonical(*found, ec).string());
			if (a_depth >= 8 || a_seen.contains(normAbs)) {
				REX::WARN("[recx] {} {}: base '{}' cycle", a_relFile, a_at, rawName);
				continue;
			}
			json_min::Value doc;
			std::string     refusal, err;
			if (!json_min::ReadRecxFile(*found, doc, refusal, err)) {
				REX::WARN("[recx] {} {}: base '{}' not-part ({})", a_relFile, a_at, rawName, refusal);
				continue;
			}
			WarnDuplicateKeys(doc, found->filename().string(), "");
			const auto* partVal = doc.FindCI("part");
			if (!partVal || !partVal->IsObject()) {
				REX::WARN("[recx] {} {}: base '{}' not-part", a_relFile, a_at, rawName);
				continue;
			}
			a_seen.insert(normAbs);
			const auto expanded = ExpandBaseParts(*partVal, *found, a_catDir, a_relFile, a_at, a_depth + 1, a_seen);
			a_seen.erase(normAbs);
			under = DeepMergeObjects(under, expanded);
		}

		json_min::Value own;
		json_min::Value::Object ownObj;
		for (const auto& [k, v] : a_entry.AsObject().members) {
			if (!json_min::EqualFoldASCII(k, "base")) {
				ownObj.members.emplace_back(k, v);
			}
		}
		own.data = std::move(ownObj);
		return DeepMergeObjects(under, own);
	}

	struct ParsedCondition
	{
		bool                                enabled{ true };
		MatchWhen                           when{ MatchWhen::kAlways };
		bool                                hasExplicitWhen{ false };
		std::optional<RecxFormRef>          keyword;
		std::vector<RecxFormRef>            mods;
		std::optional<RecxFormRef>          requireAttachPoint;
		std::int32_t                        priority{ 0 };
		std::vector<std::string>            pluginsLower;
		std::vector<RecxFormRef>            forms;
		std::unordered_set<std::string>     formTypesUpper;
		bool                                hasPluginFilter{ false };
		bool                                hasFormFilter{ false };
		bool                                hasFormTypeFilter{ false };
		bool                                debugLog{ false };
	};

	struct ParsedSwapItem
	{
		std::string from;
		std::string to;
		std::string toFirstPerson;
	};

	std::optional<ParsedCondition> ParseConditionBlock(
		const json_min::Value& a_val,
		std::string_view       a_file,
		std::string_view       a_entryAt,
		std::string_view       a_blockKey)
	{
		if (!a_val.IsObject()) {
			REX::WARN("[recx] {} {}: '{}' not-object", a_file, a_entryAt, a_blockKey);
			return std::nullopt;
		}
		const std::string at = std::string(a_entryAt) + "/" + std::string(a_blockKey);
		static const std::vector<std::string_view> kCondKeys{
			"enabled", "when", "keyword", "mod", "requireAttachPoint",
			"priority", "plugins", "forms", "formTypes", "debugLog"
		};
		static const std::vector<std::string_view> kWhenWords{
			"missingKeyword", "hasKeyword", "fitted", "notFitted", "always"
		};
		static const std::vector<std::string_view> kFormTypes{
			"OMOD", "ARMO", "WEAP", "MISC", "KEYM", "ALCH", "AMMO", "BOOK", "NOTE", "STAT", "ACTI", "FURN", "CONT"
		};

		ParsedCondition out;
		for (const auto& [k, v] : a_val.AsObject().members) {
			if (IsRecxNoteKey(k)) {
				continue;
			}
			if (IsRecxModKey(k)) {
				REX::WARN("[recx] {} {}: mod-key '{}' skipped", a_file, at, k);
				continue;
			}
			if (json_min::EqualFoldASCII(k, "enabled")) {
				if (!v.IsBool()) {
					REX::WARN("[recx] {} {}: '{}' not-boolean", a_file, at, k);
					continue;
				}
				out.enabled = v.AsBool(true);
			} else if (json_min::EqualFoldASCII(k, "debugLog")) {
				if (!v.IsBool()) {
					REX::WARN("[recx] {} {}: '{}' not-boolean", a_file, at, k);
					continue;
				}
				out.debugLog = v.AsBool(false);
			} else if (json_min::EqualFoldASCII(k, "when")) {
				if (!v.IsString()) {
					REX::WARN("[recx] {} {}: '{}' not-word", a_file, at, k);
					return std::nullopt;
				}
				const auto& w = v.AsString();
				if (json_min::EqualFoldASCII(w, "missingKeyword")) {
					out.when = MatchWhen::kMissingKeyword;
				} else if (json_min::EqualFoldASCII(w, "hasKeyword")) {
					out.when = MatchWhen::kHasKeyword;
				} else if (json_min::EqualFoldASCII(w, "fitted")) {
					out.when = MatchWhen::kFitted;
				} else if (json_min::EqualFoldASCII(w, "notFitted")) {
					out.when = MatchWhen::kNotFitted;
				} else if (json_min::EqualFoldASCII(w, "always")) {
					out.when = MatchWhen::kAlways;
				} else {
					const auto sug = SuggestKey(w, kWhenWords);
					if (!sug.empty()) {
						REX::WARN("[recx] {} {}: when '{}' not-word - did you mean '{}'?", a_file, at, w, sug);
					} else {
						REX::WARN("[recx] {} {}: when '{}' not-word", a_file, at, w);
					}
					return std::nullopt;
				}
				out.hasExplicitWhen = true;
			} else if (json_min::EqualFoldASCII(k, "keyword")) {
				RecxFormRef ref;
				if (!v.IsString() || !ParseRecxFormRef(v.AsString(), ref)) {
					REX::WARN("[recx] {} {}: '{}' not-form", a_file, at, k);
					continue;
				}
				out.keyword = std::move(ref);
			} else if (json_min::EqualFoldASCII(k, "requireAttachPoint")) {
				RecxFormRef ref;
				if (!v.IsString() || !ParseRecxFormRef(v.AsString(), ref)) {
					REX::WARN("[recx] {} {}: '{}' not-form", a_file, at, k);
					continue;
				}
				out.requireAttachPoint = std::move(ref);
			} else if (json_min::EqualFoldASCII(k, "mod")) {
				if (v.IsString()) {
					RecxFormRef ref;
					if (!ParseRecxFormRef(v.AsString(), ref)) {
						REX::WARN("[recx] {} {}: '{}' not-form", a_file, at, k);
						continue;
					}
					out.mods.push_back(std::move(ref));
				} else if (v.IsArray()) {
					std::vector<RecxFormRef> parsed;
					for (std::size_t i = 0; i < v.AsArray().size(); ++i) {
						const auto& mv = v.AsArray()[i];
						RecxFormRef ref;
						if (!mv.IsString() || !ParseRecxFormRef(mv.AsString(), ref)) {
							REX::WARN("[recx] {} {}/{}/{}: not-form", a_file, at, k, i);
							continue;
						}
						parsed.push_back(std::move(ref));
					}
					if (parsed.empty()) {
						REX::WARN("[recx] {} {}: '{}' empty", a_file, at, k);
						continue;
					}
					out.mods = std::move(parsed);
				} else {
					REX::WARN("[recx] {} {}: '{}' not-form", a_file, at, k);
					continue;
				}
			} else if (json_min::EqualFoldASCII(k, "priority")) {
				if (!v.IsInt()) {
					REX::WARN("[recx] {} {}: '{}' not-integer", a_file, at, k);
					continue;
				}
				const auto pv = v.AsInt(0);
				if (pv < std::numeric_limits<std::int32_t>::min() || pv > std::numeric_limits<std::int32_t>::max()) {
					REX::WARN("[recx] {} {}: '{}' not-integer (out of range)", a_file, at, k);
					continue;
				}
				out.priority = static_cast<std::int32_t>(pv);
			} else if (json_min::EqualFoldASCII(k, "plugins")) {
				if (!v.IsArray()) {
					REX::WARN("[recx] {} {}: '{}' not-list", a_file, at, k);
					continue;
				}
				out.hasPluginFilter = true;
				for (std::size_t i = 0; i < v.AsArray().size(); ++i) {
					const auto& pv = v.AsArray()[i];
					if (!pv.IsString() || !IsValidPluginFilename(pv.AsString())) {
						REX::WARN("[recx] {} {}/{}/{}: not-plugin", a_file, at, k, i);
						continue;
					}
					out.pluginsLower.push_back(ToLowerASCII(TrimASCII(pv.AsString())));
				}
			} else if (json_min::EqualFoldASCII(k, "forms")) {
				if (!v.IsArray()) {
					REX::WARN("[recx] {} {}: '{}' not-list", a_file, at, k);
					continue;
				}
				out.hasFormFilter = true;
				for (std::size_t i = 0; i < v.AsArray().size(); ++i) {
					const auto& fv = v.AsArray()[i];
					RecxFormRef ref;
					if (!fv.IsString() || !ParseRecxFormRef(fv.AsString(), ref)) {
						REX::WARN("[recx] {} {}/{}/{}: not-form", a_file, at, k, i);
						continue;
					}
					out.forms.push_back(std::move(ref));
				}
			} else if (json_min::EqualFoldASCII(k, "formTypes")) {
				if (!v.IsArray()) {
					REX::WARN("[recx] {} {}: '{}' not-list", a_file, at, k);
					continue;
				}
				out.hasFormTypeFilter = true;
				for (std::size_t i = 0; i < v.AsArray().size(); ++i) {
					const auto& ftv = v.AsArray()[i];
					if (!ftv.IsString()) {
						REX::WARN("[recx] {} {}/{}/{}: not-word", a_file, at, k, i);
						continue;
					}
					const auto up = ToUpperASCII(ftv.AsString());
					bool       known = false;
					for (const auto cand : kFormTypes) {
						if (up == cand) {
							known = true;
							break;
						}
					}
					if (!known) {
						const auto sug = SuggestKey(ftv.AsString(), kFormTypes);
						if (!sug.empty()) {
							REX::WARN("[recx] {} {}/{}/{}: '{}' not-word - did you mean '{}'?", a_file, at, k, i, ftv.AsString(), sug);
						} else {
							REX::WARN("[recx] {} {}/{}/{}: '{}' not-word", a_file, at, k, i, ftv.AsString());
						}
						continue;
					}
					out.formTypesUpper.insert(up);
				}
			} else {
				WarnUnknownKey(a_file, at, k, kCondKeys);
			}
		}

		if (!out.hasExplicitWhen) {
			if (out.keyword.has_value()) {
				out.when = MatchWhen::kHasKeyword;
			} else if (!out.mods.empty()) {
				out.when = MatchWhen::kFitted;
			} else {
				out.when = MatchWhen::kAlways;
			}
		}
		if ((out.when == MatchWhen::kHasKeyword || out.when == MatchWhen::kMissingKeyword) && !out.keyword.has_value()) {
			REX::WARN("[recx] {} {}: keyword missing for when={}", a_file, at, MatchWhenName(out.when));
			return std::nullopt;
		}
		if ((out.when == MatchWhen::kFitted || out.when == MatchWhen::kNotFitted) && out.mods.empty()) {
			REX::WARN("[recx] {} {}: mod missing for when={}", a_file, at, MatchWhenName(out.when));
			return std::nullopt;
		}
		return out;
	}

	std::optional<std::vector<ParsedSwapItem>> ParseSwapsBlock(
		const json_min::Value& a_val,
		std::string_view       a_file,
		std::string_view       a_entryAt,
		std::string_view       a_blockKey)
	{
		if (!a_val.IsArray()) {
			REX::WARN("[recx] {} {}: '{}' not-list", a_file, a_entryAt, a_blockKey);
			return std::nullopt;
		}
		const std::string at = std::string(a_entryAt) + "/" + std::string(a_blockKey);
		static const std::vector<std::string_view> kSwapKeys{ "from", "to", "toFirstPerson" };

		std::vector<ParsedSwapItem> out;
		const auto&                 arr = a_val.AsArray();
		for (std::size_t i = 0; i < arr.size(); ++i) {
			const auto& item = arr[i];
			const auto  iat = at + "/" + std::to_string(i);
			if (!item.IsObject()) {
				REX::WARN("[recx] {} {}: not-object", a_file, iat);
				continue;
			}
			ParsedSwapItem parsed;
			for (const auto& [sk, sv] : item.AsObject().members) {
				if (IsRecxNoteKey(sk)) {
					continue;
				}
				if (IsRecxModKey(sk)) {
					REX::WARN("[recx] {} {}: mod-key '{}' skipped", a_file, iat, sk);
					continue;
				}
				if (json_min::EqualFoldASCII(sk, "from")) {
					if (!sv.IsString() || !IsMeshPath(sv.AsString())) {
						REX::WARN("[recx] {} {}: '{}' not-mesh", a_file, iat, sk);
						continue;
					}
					parsed.from = std::string(TrimASCII(sv.AsString()));
				} else if (json_min::EqualFoldASCII(sk, "to")) {
					if (!sv.IsString() || !IsMeshPath(sv.AsString())) {
						REX::WARN("[recx] {} {}: '{}' not-mesh", a_file, iat, sk);
						continue;
					}
					parsed.to = std::string(TrimASCII(sv.AsString()));
				} else if (json_min::EqualFoldASCII(sk, "toFirstPerson")) {
					if (!sv.IsString() || !IsMeshPath(sv.AsString())) {
						REX::WARN("[recx] {} {}: '{}' not-mesh", a_file, iat, sk);
						continue;
					}
					parsed.toFirstPerson = std::string(TrimASCII(sv.AsString()));
				} else {
					WarnUnknownKey(a_file, iat, sk, kSwapKeys);
				}
			}
			if (parsed.from.empty() || parsed.to.empty()) {
				REX::WARN("[recx] {} {}: '{}' missing", a_file, iat, parsed.from.empty() ? "from" : "to");
				continue;
			}
			out.push_back(std::move(parsed));
		}
		if (out.empty()) {
			REX::WARN("[recx] {} {}: '{}' empty", a_file, a_entryAt, a_blockKey);
			return std::nullopt;
		}
		return out;
	}

	template <class T>
	struct BlockClaim
	{
		std::int32_t providerOrder{ 0 };
		std::string  provider;
		std::string  relPath;
		std::string  relPathLower;
		std::size_t  entryIndex{ 0 };
		std::string  recordId;
		T            value;
	};

	struct ResolvedOwnRecord
	{
		std::string                             id;
		std::vector<BlockClaim<ParsedCondition>> condClaims;
		std::vector<BlockClaim<std::vector<ParsedSwapItem>>> swapClaims;
	};

	template <class T>
	const BlockClaim<T>* PickWinningClaim(
		std::vector<BlockClaim<T>>& a_claims,
		std::string_view            a_recordId,
		std::string_view            a_blockName)
	{
		if (a_claims.empty()) {
			return nullptr;
		}
		std::sort(a_claims.begin(), a_claims.end(), [](const BlockClaim<T>& a_l, const BlockClaim<T>& a_r) {
			if (a_l.providerOrder != a_r.providerOrder) {
				return a_l.providerOrder > a_r.providerOrder;  // later provider wins
			}
			if (a_l.relPathLower != a_r.relPathLower) {
				return a_l.relPathLower < a_r.relPathLower;  // first file by path wins
			}
			return a_l.entryIndex < a_r.entryIndex;  // first entry wins
		});

		const auto& winner = a_claims[0];
		std::unordered_map<std::string, const BlockClaim<T>*> firstByProvider;
		for (std::size_t i = 0; i < a_claims.size(); ++i) {
			const auto& claim = a_claims[i];
			const auto  provKey = ToLowerASCII(claim.provider);
			const auto [it, inserted] = firstByProvider.emplace(provKey, &claim);
			if (!inserted) {
				REX::WARN(
					"[recx] CONFLICT ModelSwaps '{}' block {}: {}#{} wins over {}#{}",
					a_recordId,
					a_blockName,
					it->second->relPath,
					it->second->entryIndex,
					claim.relPath,
					claim.entryIndex);
			} else if (i > 0) {
				REX::INFO(
					"[recx] ModelSwaps '{}' block {}: {}#{} ({}) wins over {}#{} ({})",
					a_recordId,
					a_blockName,
					winner.relPath,
					winner.entryIndex,
					winner.provider,
					claim.relPath,
					claim.entryIndex,
					claim.provider);
			}
		}
		return &winner;
	}

	void CollectRuleModSets(RE::TESDataHandler* a_dh, CompiledRule& a_rule)
	{
		const auto&         mods = a_dh->GetFormArray<Mod>();
		const std::uint16_t apIdx = a_rule.requireAttachPoint
			? RE::BGSKeyword::GetIndexForTypedKeyword(a_rule.requireAttachPoint, RE::KeywordType::kAttachPoint)
			: static_cast<std::uint16_t>(0xFFFF);

		std::unordered_map<RE::TESFormID, std::vector<RE::TESFormID>> includes;
		for (const auto* mod : mods) {
			if (!mod) {
				continue;
			}
			const auto fid = mod->GetFormID();
			if (apIdx != 0xFFFF && mod->attachPoint.keywordIndex == apIdx) {
				a_rule.attachPointModIDs.insert(fid);
			}

			RE::BGSMod::Container::Data data{};
			static_cast<const RE::BGSMod::Container*>(mod)->GetData(&data);
			if (a_rule.keyword) {
				for (std::uint32_t i = 0; i < data.propertyModCount; ++i) {
					const auto& pm = data.propertyMods[i];
					if (pm.type == RE::BGSMod::Property::TYPE::kForm && pm.data.form == a_rule.keyword) {
						if (pm.op == RE::BGSMod::Property::OP::kRem) {
							a_rule.keywordRemModIDs.insert(fid);
						} else {
							a_rule.keywordAddModIDs.insert(fid);
						}
					}
				}
			}
			for (std::uint32_t i = 0; i < data.attachmentCount; ++i) {
				if (const auto* child = data.attachments[i].mod) {
					includes[fid].push_back(child->GetFormID());
				}
			}
		}

		// Propagate keyword adds & fitted OMOD membership transitively through OMOD Includes (fixed point).
		auto propagateSet = [&](std::unordered_set<RE::TESFormID>& a_set) {
			if (a_set.empty()) {
				return;
			}
			bool changed = true;
			while (changed) {
				changed = false;
				for (const auto& [parentID, children] : includes) {
					if (a_set.contains(parentID)) {
						continue;
					}
					for (const auto childID : children) {
						if (a_set.contains(childID)) {
							a_set.insert(parentID);
							changed = true;
							break;
						}
					}
				}
			}
		};
		propagateSet(a_rule.keywordAddModIDs);
		propagateSet(a_rule.fittedModIDs);
	}

	void LoadRecxAndBind()
	{
		namespace fs = std::filesystem;
		auto* dh = RE::TESDataHandler::GetSingleton();
		if (!dh) {
			REX::ERROR("TESDataHandler unavailable at kGameDataReady");
			return;
		}

		const fs::path  pluginsDir = FindPluginsDirectory();
		std::error_code ec;
		if (!fs::exists(pluginsDir, ec) || !fs::is_directory(pluginsDir, ec)) {
			REX::WARN("[recx] plugins directory not found: '{}' (0 ModelSwaps loaded)", pluginsDir.string());
			return;
		}

		// Build combined plugin load-order map (full + light plugins in true load order, first stem wins).
		std::unordered_map<std::string, std::int32_t> pluginPlace;
		std::int32_t                                  pluginCount = 0;
		for (const auto* file : dh->files) {
			if (!file || !file->IsActive() || !file->filename[0]) {
				continue;
			}
			const std::string stem = ToLowerASCII(fs::path(file->filename).stem().string());
			pluginPlace.try_emplace(stem, pluginCount);
			++pluginCount;
		}

		// Discover providers under Data\Plugins\<Provider>
		std::vector<std::string> providers;
		for (const auto& e : fs::directory_iterator(pluginsDir, ec)) {
			if (e.is_directory(ec)) {
				providers.push_back(e.path().filename().string());
			}
		}
		std::sort(providers.begin(), providers.end(), [](const std::string& a_l, const std::string& a_r) {
			return ToLowerASCII(a_l) < ToLowerASCII(a_r);
		});

		std::vector<std::string> formless;
		for (const auto& p : providers) {
			if (!pluginPlace.contains(ToLowerASCII(p))) {
				formless.push_back(p);
			}
		}

		auto providerOrderOf = [&](const std::string& a_provider) -> std::int32_t {
			const auto folded = ToLowerASCII(a_provider);
			if (const auto it = pluginPlace.find(folded); it != pluginPlace.end()) {
				return it->second;
			}
			for (std::size_t i = 0; i < formless.size(); ++i) {
				if (formless[i] == a_provider) {
					return pluginCount + static_cast<std::int32_t>(i);
				}
			}
			return pluginCount;
		};

		std::unordered_map<std::string, ResolvedOwnRecord> ownRecords;
		std::uint32_t                                      filesScanned = 0;
		std::uint32_t                                      partFilesSkipped = 0;
		std::uint32_t                                      filesRefused = 0;
		std::uint32_t                                      entriesRefused = 0;

		static const std::vector<std::string_view> kTopKeys{ "entries", "version", "part" };
		static const std::vector<std::string_view> kEntryKeys{ "modelSwap", "name", "version", "base", "override", "condition", "swaps" };

		for (const auto& provider : providers) {
			const auto catDirOpt = FindChildCaseFree(pluginsDir / provider, "ModelSwaps");
			if (!catDirOpt || !fs::is_directory(*catDirOpt, ec)) {
				continue;
			}
			const fs::path& catDir = *catDirOpt;

			// Scan direct .recx files + 1-level direct subfolders (recx 1.3).
			std::vector<fs::path> recxFiles;
			for (const auto& e : fs::directory_iterator(catDir, ec)) {
				if (e.is_regular_file(ec) && json_min::EqualFoldASCII(e.path().extension().string(), ".recx")) {
					recxFiles.push_back(e.path());
				} else if (e.is_directory(ec)) {
					for (const auto& sub : fs::directory_iterator(e.path(), ec)) {
						if (sub.is_regular_file(ec) && json_min::EqualFoldASCII(sub.path().extension().string(), ".recx")) {
							recxFiles.push_back(sub.path());
						}
					}
				}
			}
			std::sort(recxFiles.begin(), recxFiles.end(), [](const fs::path& a_l, const fs::path& a_r) {
				return ToLowerASCII(a_l.string()) < ToLowerASCII(a_r.string());
			});

			const std::int32_t pOrder = providerOrderOf(provider);
			for (const auto& filePath : recxFiles) {
				++filesScanned;
				std::string relPath = "Data/Plugins/" + provider + "/" +
									  fs::relative(filePath, pluginsDir / provider, ec).generic_string();
				const std::string relPathLower = ToLowerASCII(relPath);

				json_min::Value doc;
				std::string     refusal, err;
				if (!json_min::ReadRecxFile(filePath, doc, refusal, err)) {
					REX::WARN("[recx] refused '{}' ({}): {}", relPath, refusal, err);
					++filesRefused;
					continue;
				}
				WarnDuplicateKeys(doc, relPath, "");
				for (const auto& [k, _] : doc.AsObject().members) {
					if (IsRecxNoteKey(k)) {
						continue;
					}
					if (!json_min::EqualFoldASCII(k, "entries") &&
						!json_min::EqualFoldASCII(k, "version") &&
						!json_min::EqualFoldASCII(k, "part")) {
						WarnUnknownKey(relPath, "/", k, kTopKeys);
					}
				}

				const auto* entriesPair = doc.FindEntryCI("entries");
				if (!entriesPair && doc.FindCI("part") != nullptr) {
					++partFilesSkipped;
					continue;  // 1.8 part file (read only through an entry's `base`)
				}
				if (!entriesPair || !entriesPair->second.IsArray()) {
					REX::WARN("[recx] refused '{}' (no-entries)", relPath);
					++filesRefused;
					continue;
				}

				const auto& entries = entriesPair->second.AsArray();
				for (std::size_t idx = 0; idx < entries.size(); ++idx) {
					const std::string entryAt = "/" + entriesPair->first + "/" + std::to_string(idx);
					if (!entries[idx].IsObject()) {
						REX::WARN("[recx] refused '{}'#{} (not-object)", relPath, idx);
						++entriesRefused;
						continue;
					}

					std::unordered_set<std::string> seenParts;
					const json_min::Value           entry = ExpandBaseParts(entries[idx], filePath, catDir, relPath, entryAt, 0, seenParts);

					std::string                                ownId;
					bool                                       hasId = false;
					std::optional<ParsedCondition>             parsedCond;
					std::optional<std::vector<ParsedSwapItem>> parsedSwaps;

					for (const auto& [k, v] : entry.AsObject().members) {
						if (IsRecxNoteKey(k) || json_min::EqualFoldASCII(k, "version") ||
							json_min::EqualFoldASCII(k, "name") || json_min::EqualFoldASCII(k, "override")) {
							continue;
						}
						if (IsRecxModKey(k)) {
							REX::WARN("[recx] {} {}: mod-key '{}' skipped", relPath, entryAt, k);
							continue;
						}
						if (json_min::EqualFoldASCII(k, "modelSwap")) {
							if (v.IsString()) {
								const auto trimmed = TrimASCII(v.AsString());
								if (!trimmed.empty()) {
									ownId = std::string(trimmed);
									hasId = true;
								}
							}
						} else if (json_min::EqualFoldASCII(k, "condition")) {
							parsedCond = ParseConditionBlock(v, relPath, entryAt, k);
						} else if (json_min::EqualFoldASCII(k, "swaps")) {
							parsedSwaps = ParseSwapsBlock(v, relPath, entryAt, k);
						} else {
							WarnUnknownKey(relPath, entryAt, k, kEntryKeys);
						}
					}

					if (!hasId) {
						REX::WARN("[recx] refused '{}'#{} (keys: missing or blank modelSwap id)", relPath, idx);
						++entriesRefused;
						continue;
					}

					const auto foldedId = ToLowerASCII(ownId);
					auto&      rec = ownRecords[foldedId];
					if (rec.id.empty()) {
						rec.id = ownId;
					}
					if (parsedCond.has_value()) {
						rec.condClaims.push_back(BlockClaim<ParsedCondition>{
							pOrder, provider, relPath, relPathLower, idx, ownId, std::move(*parsedCond) });
					}
					if (parsedSwaps.has_value()) {
						rec.swapClaims.push_back(BlockClaim<std::vector<ParsedSwapItem>>{
							pOrder, provider, relPath, relPathLower, idx, ownId, std::move(*parsedSwaps) });
					}
				}
			}
		}

		REX::INFO(
			"[recx] ModelSwaps: {} file(s) scanned ({} part, {} refused, {} entries refused), {} record(s)",
			filesScanned,
			partFilesSkipped,
			filesRefused,
			entriesRefused,
			ownRecords.size());

		// Resolve winners block-by-block in deterministic ID order and compile active rules.
		std::vector<std::string> sortedIds;
		sortedIds.reserve(ownRecords.size());
		for (const auto& [foldedId, _] : ownRecords) {
			sortedIds.push_back(foldedId);
		}
		std::sort(sortedIds.begin(), sortedIds.end());

		for (const auto& foldedId : sortedIds) {
			auto&       rec = ownRecords[foldedId];
			const auto* winCond = PickWinningClaim(rec.condClaims, rec.id, "condition");
			const auto* winSwaps = PickWinningClaim(rec.swapClaims, rec.id, "swaps");
			const std::string canonicalId = winCond ? winCond->recordId : (winSwaps ? winSwaps->recordId : rec.id);

			if (!winSwaps) {
				REX::WARN("[recx] ModelSwaps '{}': no valid 'swaps' block - skipped", canonicalId);
				continue;
			}

			ParsedCondition cond{};
			if (winCond) {
				cond = winCond->value;
			}
			if (!cond.enabled) {
				REX::INFO(
					"[recx] ModelSwaps '{}': disabled by {}#{}",
					canonicalId,
					winCond ? winCond->relPath : "",
					winCond ? winCond->entryIndex : 0);
				continue;
			}

			auto rule = std::make_unique<CompiledRule>();
			rule->id = canonicalId;
			rule->when = cond.when;
			rule->priority = cond.priority;
			rule->debugLog = cond.debugLog;
			rule->providerOrder = winCond ? std::max(winCond->providerOrder, winSwaps->providerOrder) : winSwaps->providerOrder;
			rule->tieBreakPathLower = winSwaps->relPathLower;
			rule->sourceSummary = winCond
				? (winCond->relPath + "#" + std::to_string(winCond->entryIndex) + " + " + winSwaps->relPath + "#" + std::to_string(winSwaps->entryIndex))
				: (winSwaps->relPath + "#" + std::to_string(winSwaps->entryIndex));

			if (cond.when == MatchWhen::kHasKeyword || cond.when == MatchWhen::kMissingKeyword) {
				rule->keyword = ResolveRecxForm<RE::BGSKeyword>(dh, *cond.keyword);
				if (!rule->keyword) {
					REX::WARN(
						"[recx] ModelSwaps '{}': keyword '{}|0x{:08X}' not found in load order - skipped",
						rule->id,
						cond.keyword->plugin,
						cond.keyword->localID);
					continue;
				}
			}

			if (cond.when == MatchWhen::kFitted || cond.when == MatchWhen::kNotFitted) {
				for (const auto& mref : cond.mods) {
					if (const auto fid = ResolveRecxFormID(dh, mref); fid != 0) {
						rule->fittedModIDs.insert(fid);
					} else {
						REX::WARN(
							"[recx] ModelSwaps '{}': mod '{}|0x{:08X}' not found in load order",
							rule->id,
							mref.plugin,
							mref.localID);
					}
				}
				if (rule->fittedModIDs.empty()) {
					REX::WARN("[recx] ModelSwaps '{}': 0 resolved mods for when={} - skipped", rule->id, MatchWhenName(cond.when));
					continue;
				}
			}

			if (cond.requireAttachPoint.has_value()) {
				rule->requireAttachPoint = ResolveRecxForm<RE::BGSKeyword>(dh, *cond.requireAttachPoint);
				if (!rule->requireAttachPoint) {
					REX::WARN(
						"[recx] ModelSwaps '{}': requireAttachPoint '{}|0x{:08X}' not found - skipped",
						rule->id,
						cond.requireAttachPoint->plugin,
						cond.requireAttachPoint->localID);
					continue;
				}
			}

			rule->hasPluginFilter = cond.hasPluginFilter;
			rule->hasFormFilter = cond.hasFormFilter;
			rule->hasFormTypeFilter = cond.hasFormTypeFilter;
			rule->pluginFilterLower = std::move(cond.pluginsLower);
			rule->formTypeFilterUpper = std::move(cond.formTypesUpper);
			for (const auto& fref : cond.forms) {
				if (const auto fid = ResolveRecxFormID(dh, fref); fid != 0) {
					rule->formFilter.insert(fid);
				} else {
					REX::WARN(
						"[recx] ModelSwaps '{}': filter form '{}|0x{:08X}' not found",
						rule->id,
						fref.plugin,
						fref.localID);
				}
			}
			if (rule->hasPluginFilter && rule->pluginFilterLower.empty()) {
				REX::WARN("[recx] ModelSwaps '{}': explicit 'plugins' filter resolved to 0 entries - skipped", rule->id);
				continue;
			}
			if (rule->hasFormTypeFilter && rule->formTypeFilterUpper.empty()) {
				REX::WARN("[recx] ModelSwaps '{}': explicit 'formTypes' filter resolved to 0 entries - skipped", rule->id);
				continue;
			}
			if (rule->hasFormFilter && rule->formFilter.empty()) {
				REX::WARN("[recx] ModelSwaps '{}': explicit 'forms' filter resolved to 0 loaded forms - skipped", rule->id);
				continue;
			}

			for (const auto& item : winSwaps->value) {
				SwapDef def;
				def.fromDisplay = CleanModelPath(item.from);
				def.fromNorm = ToLowerASCII(def.fromDisplay);
				def.to = CleanModelPath(item.to);
				if (def.fromNorm.empty() || def.to.empty()) {
					continue;
				}
				if (!ModelExistsInDB(def.to.c_str())) {
					REX::WARN("[recx] ModelSwaps '{}': target mesh '{}' missing from Data/BA2 - swap skipped", rule->id, def.to);
					continue;
				}
				const std::string orig1st = InsertFirstPersonSuffix(def.fromDisplay);
				const std::string to1st = InsertFirstPersonSuffix(def.to);
				def.origHasFirstPerson = ModelExistsInDB(orig1st.c_str());
				def.toHasFirstPerson = ModelExistsInDB(to1st.c_str());
				if (!item.toFirstPerson.empty()) {
					const auto cleaned = CleanModelPath(item.toFirstPerson);
					if (ModelExistsInDB(cleaned.c_str())) {
						def.toFirstPersonExplicit = cleaned;
						def.hasExplicitFirstPerson = true;
						g_hasAnyExplicitFirstPerson = true;
					} else {
						REX::WARN("[recx] ModelSwaps '{}': explicit toFirstPerson '{}' missing from Data/BA2 - ignored", rule->id, cleaned);
					}
				}
				rule->swaps.push_back(std::move(def));
			}

			if (rule->swaps.empty()) {
				REX::WARN("[recx] ModelSwaps '{}': 0 valid swap entries after mesh existence checks - skipped", rule->id);
				continue;
			}

			CollectRuleModSets(dh, *rule);
			REX::INFO(
				"modelSwap '{}' [{}] when={} prio={} order={} swaps={} kw={:08X} kwAddMods={} fittedMods={} apMods={}",
				rule->id,
				rule->sourceSummary,
				MatchWhenName(rule->when),
				rule->priority,
				rule->providerOrder,
				rule->swaps.size(),
				rule->keyword ? rule->keyword->GetFormID() : 0u,
				rule->keywordAddModIDs.size(),
				rule->fittedModIDs.size(),
				rule->attachPointModIDs.size());

			g_rules.push_back(std::move(rule));
		}

		// Index all rule swaps by normalized 'from' path for O(N) binding across every supported form type.
		std::unordered_map<std::string, std::vector<BoundSwap>> byFromPath;
		std::unordered_map<const SwapDef*, std::uint32_t>       bindCounts;
		for (const auto& rulePtr : g_rules) {
			for (const auto& sw : rulePtr->swaps) {
				byFromPath[sw.fromNorm].push_back(BoundSwap{ rulePtr.get(), &sw });
				bindCounts[&sw] = 0;
			}
		}

		std::uint32_t totalBindings = 0;
		auto tryBindModel = [&](const RE::TESForm* a_owner, const char* a_typeTag, const RE::TESModel* a_model) {
			if (!a_owner || !a_model || !a_model->model.c_str() || !*a_model->model.c_str()) {
				return;
			}
			const auto norm = NormalizeModelPath(a_model->model.c_str());
			const auto it = byFromPath.find(norm);
			if (it == byFromPath.end()) {
				return;
			}
			for (const auto& bound : it->second) {
				if (bound.rule->hasFormTypeFilter && !bound.rule->formTypeFilterUpper.contains(a_typeTag)) {
					continue;
				}
				if (bound.rule->hasFormFilter && !bound.rule->formFilter.contains(a_owner->GetFormID())) {
					continue;
				}
				if (bound.rule->hasPluginFilter && !MatchesPluginFilter(a_owner, bound.rule->pluginFilterLower)) {
					continue;
				}
				g_boundTable[a_model].push_back(bound);
				++bindCounts[bound.swap];
				++totalBindings;
			}
		};

		auto bindDirectFormType = [&]<class T>(const char* a_typeTag) {
			for (const auto* form : dh->GetFormArray<T>()) {
				if (form) {
					tryBindModel(form, a_typeTag, static_cast<const RE::TESModel*>(form));
				}
			}
		};

		bindDirectFormType.operator()<Mod>("OMOD");

		for (const auto* armo : dh->GetFormArray<RE::TESObjectARMO>()) {
			if (!armo) {
				continue;
			}
			tryBindModel(armo, "ARMO", &armo->worldModel[0]);
			tryBindModel(armo, "ARMO", &armo->worldModel[1]);
		}

		for (const auto* weap : dh->GetFormArray<RE::TESObjectWEAP>()) {
			if (!weap) {
				continue;
			}
			tryBindModel(weap, "WEAP", static_cast<const RE::TESModel*>(weap));
			if (weap->firstPersonModel) {
				tryBindModel(weap, "WEAP", weap->firstPersonModel);
			}
		}

		bindDirectFormType.operator()<RE::TESObjectMISC>("MISC");
		bindDirectFormType.operator()<RE::TESKey>("KEYM");
		bindDirectFormType.operator()<RE::AlchemyItem>("ALCH");
		bindDirectFormType.operator()<RE::TESAmmo>("AMMO");
		bindDirectFormType.operator()<RE::TESObjectBOOK>("BOOK");
		bindDirectFormType.operator()<RE::BGSNote>("NOTE");
		bindDirectFormType.operator()<RE::TESObjectSTAT>("STAT");
		bindDirectFormType.operator()<RE::TESObjectACTI>("ACTI");
		bindDirectFormType.operator()<RE::TESFurniture>("FURN");
		bindDirectFormType.operator()<RE::TESObjectCONT>("CONT");

		// Sort each bound model's rules: priority descending, then later .recx provider, then path order.
		for (auto& [key, vec] : g_boundTable) {
			std::stable_sort(vec.begin(), vec.end(), [](const BoundSwap& a_l, const BoundSwap& a_r) {
				if (a_l.rule->priority != a_r.rule->priority) {
					return a_l.rule->priority > a_r.rule->priority;
				}
				if (a_l.rule->providerOrder != a_r.rule->providerOrder) {
					return a_l.rule->providerOrder > a_r.rule->providerOrder;
				}
				return a_l.rule->tieBreakPathLower < a_r.rule->tieBreakPathLower;
			});
		}

		// Collect every unique live TESModel vtable owning at least one bound model, record its original slot 7
		// BEFORE setting g_ready and patching slot 7 (guarantees zero race with background loader threads).
		std::unordered_set<std::uintptr_t> seenVptrs;
		for (const auto& [modelPtr, _] : g_boundTable) {
			const auto vptr = *reinterpret_cast<const std::uintptr_t*>(modelPtr);
			if (!vptr || !seenVptrs.insert(vptr).second) {
				continue;
			}
			const auto slotAddr = vptr + (7 * sizeof(void*));
			const auto origFn = *reinterpret_cast<GetModel_t*>(slotAddr);
			if (origFn && origFn != &HookTESModelGetModel) {
				g_vptrOriginals.push_back(VptrHookEntry{ vptr, origFn });
			}
		}

		// Publish immutable tables before activating any TESModel::GetModel vtable hooks.
		g_ready.store(true, std::memory_order_release);

		const auto hookAddr = reinterpret_cast<std::uintptr_t>(&HookTESModelGetModel);
		for (const auto& entry : g_vptrOriginals) {
			const auto slotAddr = entry.vptr + (7 * sizeof(void*));
			REL::WriteSafeData(slotAddr, hookAddr);
			REX::INFO(
				"hooked live TESModel::GetModel vtable {:X} slot 7 (orig={:X})",
				entry.vptr,
				reinterpret_cast<std::uintptr_t>(entry.orig));
		}

		// Per-swap bind diagnostic log (explicitly flag any 0-hit entry).
		for (const auto& rulePtr : g_rules) {
			for (const auto& sw : rulePtr->swaps) {
				const auto cnt = bindCounts[&sw];
				if (cnt == 0) {
					REX::WARN(
						"  [UNBOUND] modelSwap='{}' '{}' -> '{}' (1st: orig={} to={}) bound 0 forms",
						rulePtr->id,
						sw.fromDisplay,
						sw.to,
						sw.origHasFirstPerson,
						sw.toHasFirstPerson);
				} else {
					REX::INFO(
						"  [bound] modelSwap='{}' '{}' -> '{}' (1st: orig={} to={} explicit={}) bindings={}",
						rulePtr->id,
						sw.fromDisplay,
						sw.to,
						sw.origHasFirstPerson,
						sw.toHasFirstPerson,
						sw.hasExplicitFirstPerson,
						cnt);
				}
			}
		}

		REX::INFO(
			"ready: {} modelSwap record(s), {} bound model(s) ({} total bindings), {} live GetModel vtable(s) hooked",
			g_rules.size(),
			g_boundTable.size(),
			totalBindings,
			g_vptrOriginals.size());
	}

	// ------------------------------------------------------------------ F4SE messaging
	void OnMessage(F4SE::MessagingInterface::Message* a_msg)
	{
		switch (a_msg->type) {
		case F4SE::MessagingInterface::kGameDataReady:
			if (a_msg->data && !g_ready.load(std::memory_order_relaxed)) {
				LoadRecxAndBind();
			}
			break;
		case F4SE::MessagingInterface::kPreLoadGame:
			LogCounters("preLoad");
			break;
		case F4SE::MessagingInterface::kPostLoadGame:
			LogCounters("postLoad");
			break;
		case F4SE::MessagingInterface::kNewGame:
			LogCounters("newGame");
			break;
		default:
			break;
		}
	}
}

F4SE_PLUGIN_VERSION = []() noexcept {
	F4SE::PluginVersionData data{};
	data.PluginName("ModelSwap");
	data.PluginVersion({ 1, 1, 0, 0 });
	data.AuthorName("Project Aegis");
	data.UsesAddressLibrary(true);
	data.IsLayoutDependent(true);
	return data;
}();

F4SE_PLUGIN_LOAD(const F4SE::LoadInterface* a_f4se)
{
	F4SE::Init(a_f4se, { .logName = "ModelSwap", .trampoline = true, .trampolineSize = 512 });
	if (a_f4se->IsEditor()) {
		return false;
	}
	if (!InstallEarlyHooks()) {
		REX::WARN("one or more hooks did not install cleanly; check log above");
	}
	auto* messaging = F4SE::GetMessagingInterface();
	if (!messaging || !messaging->RegisterListener(OnMessage)) {
		REX::ERROR("could not register for F4SE messages");
		return false;
	}
	REX::INFO("loaded; waiting for game data (.recx ModelSwaps reader)");
	return true;
}
