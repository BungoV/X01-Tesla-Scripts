// ModelSwap 1.0 - General, data-driven Fallout 76-style model swapper for Fallout 4 (F4SE, CommonLibF4).
//
// Reads drop-in JSON rule files from:
//   Data\F4SE\Plugins\ModelSwap\*.json
//
// Evaluates keyword presence (missingKeyword / hasKeyword) across all 3D loading paths:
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
#include <fstream>
#include <memory>
#include <sstream>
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
		kHasKeyword
	};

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
		std::string                        name;
		std::string                        sourceFile;
		MatchWhen                          when{ MatchWhen::kMissingKeyword };
		const RE::BGSKeyword*              keyword{ nullptr };
		const RE::BGSKeyword*              requireAttachPoint{ nullptr };
		std::int32_t                       priority{ 0 };
		bool                               debugLog{ false };
		std::unordered_set<RE::TESFormID>  keywordAddModIDs;
		std::unordered_set<RE::TESFormID>  keywordRemModIDs;
		std::unordered_set<RE::TESFormID>  attachPointModIDs;
		std::vector<std::string>           pluginFilterLower;
		std::unordered_set<RE::TESFormID>  formFilter;
		std::unordered_set<std::string>    formTypeFilterUpper;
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
	bool                                                             g_globalDebugLog{ false };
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

	// ------------------------------------------------------------------ string & path helpers
	std::string ToLowerASCII(std::string_view a_sv)
	{
		std::string out;
		out.reserve(a_sv.size());
		for (unsigned char c : a_sv) {
			out.push_back(static_cast<char>(std::tolower(c)));
		}
		return out;
	}

	std::string ToUpperASCII(std::string_view a_sv)
	{
		std::string out;
		out.reserve(a_sv.size());
		for (unsigned char c : a_sv) {
			out.push_back(static_cast<char>(std::toupper(c)));
		}
		return out;
	}

	std::string CleanModelPath(std::string_view a_raw)
	{
		std::string s;
		s.reserve(a_raw.size());
		for (char c : a_raw) {
			s.push_back(c == '/' ? '\\' : c);
		}
		while (!s.empty() && (s.front() == '\\' || s.front() == ' ')) {
			s.erase(s.begin());
		}
		while (!s.empty() && s.back() == ' ') {
			s.pop_back();
		}
		if (s.size() >= 7 && _strnicmp(s.c_str(), "meshes\\", 7) == 0) {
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

	bool ParsePluginFormSpec(std::string_view a_spec, std::string& a_pluginOut, RE::TESFormID& a_rawIdOut)
	{
		const std::size_t bar = a_spec.find('|');
		if (bar == std::string_view::npos || bar == 0 || bar + 1 >= a_spec.size()) {
			return false;
		}
		a_pluginOut = std::string(a_spec.substr(0, bar));
		std::string_view idStr = a_spec.substr(bar + 1);
		if (idStr.size() >= 2 && idStr[0] == '0' && (idStr[1] == 'x' || idStr[1] == 'X')) {
			idStr.remove_prefix(2);
		}
		if (idStr.empty()) {
			return false;
		}
		std::uint32_t val = 0;
		const auto [ptr, ec] = std::from_chars(idStr.data(), idStr.data() + idStr.size(), val, 16);
		if (ec != std::errc{} || ptr != idStr.data() + idStr.size()) {
			return false;
		}
		a_rawIdOut = val;
		return true;
	}

	RE::BGSKeyword* ResolveKeyword(RE::TESDataHandler* a_dh, std::string_view a_spec)
	{
		if (!a_dh || a_spec.empty()) {
			return nullptr;
		}
		std::string   plugin;
		RE::TESFormID rawID = 0;
		if (ParsePluginFormSpec(a_spec, plugin, rawID)) {
			return a_dh->LookupForm<RE::BGSKeyword>(rawID, plugin);
		}
		const std::string target{ a_spec };
		const auto&       kws = a_dh->GetFormArray<RE::BGSKeyword>();
		for (auto* kw : kws) {
			if (kw && kw->formEditorID.c_str() && _stricmp(kw->formEditorID.c_str(), target.c_str()) == 0) {
				return kw;
			}
		}
		return nullptr;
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
	bool EvaluateRule(const CompiledRule& a_rule, const ActiveContext& a_ctx, bool& a_outHasKeyword) noexcept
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
				a_outHasKeyword = false;
				return false;
			}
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

		a_outHasKeyword = hasKeyword;
		return (a_rule.when == MatchWhen::kMissingKeyword) ? !hasKeyword : hasKeyword;
	}

	const BoundSwap* SelectSwap(const RE::TESModel* a_model, bool a_forFirstPerson, bool& a_outHasKeyword) noexcept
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
			bool hasKw = false;
			if (!EvaluateRule(*bound.rule, ctx, hasKw)) {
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
			a_outHasKeyword = hasKw;
			return &bound;
		}

		if (!matchedAnyCondition) {
			g_stats.skippedCondition.fetch_add(1, std::memory_order_relaxed);
		}
		return nullptr;
	}

	void MaybeLogSwap(const BoundSwap& a_bound, const char* a_chosenPath, bool a_firstPerson, bool a_hasKeyword)
	{
		bool shouldLog = g_globalDebugLog || a_bound.rule->debugLog;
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
				"swap [{}] rule='{}' 1st={} hasKw={} '{}' -> '{}'",
				ctx.source,
				a_bound.rule->name,
				a_firstPerson,
				a_hasKeyword,
				a_bound.swap->fromDisplay,
				a_chosenPath);
		}
	}

	// ------------------------------------------------------------------ unified TESModel::GetModel hook
	// Installed dynamically at kGameDataReady onto slot 7 of every unique live vtable owning a bound TESModel.
	const char* HookTESModelGetModel(const RE::TESModel* a_self)
	{
		g_stats.getModelCalls.fetch_add(1, std::memory_order_relaxed);
		bool hasKw = false;
		if (const auto* bound = SelectSwap(a_self, g_tlsFirstPerson, hasKw)) {
			g_stats.swapsApplied.fetch_add(1, std::memory_order_relaxed);
			MaybeLogSwap(*bound, bound->swap->to.c_str(), g_tlsFirstPerson, hasKw);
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
	// Covers dropped/placed world objects of every form type (ARMO, WEAP, MISC, ALCH, AMMO, BOOK, STAT, FURN, ...).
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
	// Belt-and-suspenders coverage for any direct ARMO::LoadGraphics call outside TESObjectREFR::Load3D.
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
	// Covers Pip-Boy, Transfer, Barter, Container, Loot, and Workbench inventory 3D previews for ARMO, WEAP, MISC, etc.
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
		ScopedContext ctx{ a_self, a_overrideInstanceData, nullptr, "LoadAndAttach3D" };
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
		ScopedContext ctx{ a_self, nullptr, nullptr, "Queue3D_1" };
		return g_origQueue3D_1(a_self, a_arg2, a_arg3, a_arg4);
	}

	// BGSObjectInstanceExtra::Queue3D_2 (ID 2189021, RVA 0x00247AF0)
	using Queue3D_2_t = std::uint32_t (*)(const RE::BGSObjectInstanceExtra*, const void*);
	Queue3D_2_t g_origQueue3D_2{ nullptr };

	std::uint32_t HookQueue3D_2(const RE::BGSObjectInstanceExtra* a_self, const void* a_arg2)
	{
		g_stats.ctxQueue2.fetch_add(1, std::memory_order_relaxed);
		ScopedContext ctx{ a_self, nullptr, nullptr, "Queue3D_2" };
		return g_origQueue3D_2(a_self, a_arg2);
	}

	// BGSObjectInstanceExtra::Queue3D_3 (ID 2189022, RVA 0x00247BE0)
	using Queue3D_3_t = std::uint32_t (*)(const RE::BGSObjectInstanceExtra*, void*, void*, bool);
	Queue3D_3_t g_origQueue3D_3{ nullptr };

	std::uint32_t HookQueue3D_3(const RE::BGSObjectInstanceExtra* a_self, void* a_arg2, void* a_arg3, bool a_arg4)
	{
		g_stats.ctxQueue3.fetch_add(1, std::memory_order_relaxed);
		ScopedContext ctx{ a_self, nullptr, nullptr, "Queue3D_3" };
		return g_origQueue3D_3(a_self, a_arg2, a_arg3, a_arg4);
	}

	// BGSMod::Attachment::Mod::GetModelFileName (ID 2197516, RVA 0x004336A0)
	using GetModelFileName_t = bool (*)(const Mod*, bool, char*, std::uint32_t);
	GetModelFileName_t g_origGetModelFileName{ nullptr };

	bool HookGetModelFileName(const Mod* a_self, bool a_firstPerson, char* a_outBuf, std::uint32_t a_bufSize)
	{
		ScopedFirstPerson fp{ a_firstPerson };
		if (a_firstPerson && a_self && a_outBuf && a_bufSize > 0) {
			bool hasKw = false;
			if (const auto* bound = SelectSwap(static_cast<const RE::TESModel*>(a_self), true, hasKw)) {
				if (bound->swap->hasExplicitFirstPerson &&
					bound->swap->toFirstPersonExplicit.size() + 1 <= a_bufSize) {
					std::memcpy(
						a_outBuf,
						bound->swap->toFirstPersonExplicit.c_str(),
						bound->swap->toFirstPersonExplicit.size() + 1);
					g_stats.swapsApplied.fetch_add(1, std::memory_order_relaxed);
					g_stats.explicitFirstPersonApplied.fetch_add(1, std::memory_order_relaxed);
					MaybeLogSwap(*bound, a_outBuf, true, hasKw);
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

	// ------------------------------------------------------------------ config loading & rule compilation
	std::filesystem::path FindConfigDirectory()
	{
		namespace fs = std::filesystem;
		fs::path        rel = fs::path("Data") / "F4SE" / "Plugins" / "ModelSwap";
		std::error_code ec;
		if (fs::exists(rel, ec) && fs::is_directory(rel, ec)) {
			return rel;
		}
		wchar_t exeBuf[MAX_PATH]{};
		if (GetModuleFileNameW(nullptr, exeBuf, MAX_PATH) > 0) {
			fs::path beside = fs::path(exeBuf).parent_path() / "Data" / "F4SE" / "Plugins" / "ModelSwap";
			if (fs::exists(beside, ec) && fs::is_directory(beside, ec)) {
				return beside;
			}
		}
		return rel;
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
			for (std::uint32_t i = 0; i < data.attachmentCount; ++i) {
				if (const auto* child = data.attachments[i].mod) {
					includes[fid].push_back(child->GetFormID());
				}
			}
		}

		// Propagate keyword adds transitively through OMOD Includes (fixed point).
		bool changed = true;
		while (changed) {
			changed = false;
			for (const auto& [parentID, children] : includes) {
				if (a_rule.keywordAddModIDs.contains(parentID)) {
					continue;
				}
				for (const auto childID : children) {
					if (a_rule.keywordAddModIDs.contains(childID)) {
						a_rule.keywordAddModIDs.insert(parentID);
						changed = true;
						break;
					}
				}
			}
		}
	}

	void LoadConfigsAndBind()
	{
		namespace fs = std::filesystem;
		auto* dh = RE::TESDataHandler::GetSingleton();
		if (!dh) {
			REX::ERROR("TESDataHandler unavailable at kGameDataReady");
			return;
		}

		const fs::path  cfgDir = FindConfigDirectory();
		std::error_code ec;
		if (!fs::exists(cfgDir, ec) || !fs::is_directory(cfgDir, ec)) {
			REX::WARN("config directory not found: '{}' (0 rules loaded)", cfgDir.string());
			return;
		}

		std::vector<fs::path> jsonFiles;
		for (const auto& entry : fs::directory_iterator(cfgDir, ec)) {
			if (!entry.is_regular_file(ec)) {
				continue;
			}
			if (ToLowerASCII(entry.path().extension().string()) == ".json") {
				jsonFiles.push_back(entry.path());
			}
		}
		std::sort(jsonFiles.begin(), jsonFiles.end(), [](const fs::path& a_l, const fs::path& a_r) {
			return ToLowerASCII(a_l.filename().string()) < ToLowerASCII(a_r.filename().string());
		});

		REX::INFO("scanning '{}' ({} json config file(s))", cfgDir.string(), jsonFiles.size());

		for (const auto& filePath : jsonFiles) {
			std::ifstream ifs(filePath, std::ios::binary);
			if (!ifs) {
				REX::ERROR("failed to open config '{}'", filePath.string());
				continue;
			}
			std::ostringstream ss;
			ss << ifs.rdbuf();
			const std::string content = ss.str();

			json_min::Value  root;
			std::string      err;
			json_min::Parser parser(content);
			if (!parser.Parse(root, err) || !root.IsObject()) {
				REX::ERROR("failed to parse '{}': {}", filePath.filename().string(), err.empty() ? "root must be an object" : err);
				continue;
			}

			if (const auto* dbg = root.Find("debugLog"); dbg && dbg->AsBool(false)) {
				g_globalDebugLog = true;
			}

			const auto* rulesVal = root.Find("rules");
			if (!rulesVal || !rulesVal->IsArray()) {
				REX::WARN("'{}': missing 'rules' array - skipped", filePath.filename().string());
				continue;
			}

			for (std::size_t rIdx = 0; rIdx < rulesVal->AsArray().size(); ++rIdx) {
				const auto& rv = rulesVal->AsArray()[rIdx];
				if (!rv.IsObject()) {
					REX::WARN("'{}': rules[{}] is not an object - skipped", filePath.filename().string(), rIdx);
					continue;
				}

				auto rule = std::make_unique<CompiledRule>();
				rule->sourceFile = filePath.filename().string();
				if (const auto* v = rv.Find("name"); v && v->IsString() && !v->AsString().empty()) {
					rule->name = v->AsString();
				} else {
					rule->name = rule->sourceFile + "#rule" + std::to_string(rIdx);
				}

				if (const auto* v = rv.Find("when"); v && v->IsString()) {
					const auto w = ToLowerASCII(v->AsString());
					if (w == "missingkeyword") {
						rule->when = MatchWhen::kMissingKeyword;
					} else if (w == "haskeyword") {
						rule->when = MatchWhen::kHasKeyword;
					} else {
						REX::WARN("rule '{}': unknown 'when' value '{}' - skipped", rule->name, v->AsString());
						continue;
					}
				}

				const auto* kwVal = rv.Find("keyword");
				if (!kwVal || !kwVal->IsString() || kwVal->AsString().empty()) {
					REX::WARN("rule '{}': missing 'keyword' - skipped", rule->name);
					continue;
				}
				rule->keyword = ResolveKeyword(dh, kwVal->AsString());
				if (!rule->keyword) {
					REX::WARN("rule '{}': keyword '{}' not found in load order - rule skipped", rule->name, kwVal->AsString());
					continue;
				}

				if (const auto* apVal = rv.Find("requireAttachPoint"); apVal && apVal->IsString() && !apVal->AsString().empty()) {
					rule->requireAttachPoint = ResolveKeyword(dh, apVal->AsString());
					if (!rule->requireAttachPoint) {
						REX::WARN("rule '{}': requireAttachPoint '{}' not found - rule skipped", rule->name, apVal->AsString());
						continue;
					}
				}

				if (const auto* pVal = rv.Find("priority"); pVal && pVal->IsNumber()) {
					rule->priority = static_cast<std::int32_t>(pVal->AsInt(0));
				}
				if (const auto* dVal = rv.Find("debugLog"); dVal && dVal->IsBool()) {
					rule->debugLog = dVal->AsBool(false);
				}

				if (const auto* plVal = rv.Find("plugins"); plVal && plVal->IsArray()) {
					for (const auto& pv : plVal->AsArray()) {
						if (pv.IsString() && !pv.AsString().empty()) {
							rule->pluginFilterLower.push_back(ToLowerASCII(pv.AsString()));
						}
					}
				}

				if (const auto* ftVal = rv.Find("formTypes"); ftVal && ftVal->IsArray()) {
					for (const auto& ft : ftVal->AsArray()) {
						if (ft.IsString() && !ft.AsString().empty()) {
							rule->formTypeFilterUpper.insert(ToUpperASCII(ft.AsString()));
						}
					}
				}

				if (const auto* fmVal = rv.Find("forms"); fmVal && fmVal->IsArray()) {
					for (const auto& fv : fmVal->AsArray()) {
						if (!fv.IsString()) {
							continue;
						}
						std::string   plug;
						RE::TESFormID rawID = 0;
						if (ParsePluginFormSpec(fv.AsString(), plug, rawID)) {
							if (const auto resolved = dh->LookupFormID(rawID, plug); resolved != 0) {
								rule->formFilter.insert(resolved);
							} else {
								REX::WARN("rule '{}': form '{}' not found", rule->name, fv.AsString());
							}
						}
					}
				}

				const auto* swVal = rv.Find("swaps");
				if (!swVal || !swVal->IsArray() || swVal->AsArray().empty()) {
					REX::WARN("rule '{}': missing or empty 'swaps' array - skipped", rule->name);
					continue;
				}

				for (const auto& sv : swVal->AsArray()) {
					if (!sv.IsObject()) {
						continue;
					}
					const auto* fromVal = sv.Find("from");
					const auto* toVal = sv.Find("to");
					if (!fromVal || !fromVal->IsString() || !toVal || !toVal->IsString()) {
						REX::WARN("rule '{}': swap entry missing 'from' or 'to'", rule->name);
						continue;
					}

					SwapDef def;
					def.fromDisplay = CleanModelPath(fromVal->AsString());
					def.fromNorm = ToLowerASCII(def.fromDisplay);
					def.to = CleanModelPath(toVal->AsString());
					if (def.fromNorm.empty() || def.to.empty()) {
						continue;
					}
					if (!ModelExistsInDB(def.to.c_str())) {
						REX::WARN("rule '{}': target mesh '{}' missing from Data/BA2 - swap skipped", rule->name, def.to);
						continue;
					}

					const std::string orig1st = InsertFirstPersonSuffix(def.fromDisplay);
					const std::string to1st = InsertFirstPersonSuffix(def.to);
					def.origHasFirstPerson = ModelExistsInDB(orig1st.c_str());
					def.toHasFirstPerson = ModelExistsInDB(to1st.c_str());

					if (const auto* fpVal = sv.Find("toFirstPerson"); fpVal && fpVal->IsString() && !fpVal->AsString().empty()) {
						const auto cleaned = CleanModelPath(fpVal->AsString());
						if (ModelExistsInDB(cleaned.c_str())) {
							def.toFirstPersonExplicit = cleaned;
							def.hasExplicitFirstPerson = true;
						} else {
							REX::WARN("rule '{}': explicit toFirstPerson '{}' missing from Data/BA2 - ignored", rule->name, cleaned);
						}
					}

					rule->swaps.push_back(std::move(def));
				}

				if (rule->swaps.empty()) {
					REX::WARN("rule '{}': 0 valid swap entries after existence checks - skipped", rule->name);
					continue;
				}

				CollectRuleModSets(dh, *rule);
				REX::INFO(
					"rule '{}' [{}] when={} kw={:08X} ('{}') prio={} swaps={} kwAddMods={} kwRemMods={} apMods={}",
					rule->name,
					rule->sourceFile,
					rule->when == MatchWhen::kMissingKeyword ? "missingKeyword" : "hasKeyword",
					rule->keyword->GetFormID(),
					rule->keyword->formEditorID.c_str(),
					rule->priority,
					rule->swaps.size(),
					rule->keywordAddModIDs.size(),
					rule->keywordRemModIDs.size(),
					rule->attachPointModIDs.size());

				g_rules.push_back(std::move(rule));
			}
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
				if (!bound.rule->formTypeFilterUpper.empty() && !bound.rule->formTypeFilterUpper.contains(a_typeTag)) {
					continue;
				}
				if (!bound.rule->formFilter.empty() && !bound.rule->formFilter.contains(a_owner->GetFormID())) {
					continue;
				}
				if (!MatchesPluginFilter(a_owner, bound.rule->pluginFilterLower)) {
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

		// Bind OMOD attachments (Power Armor, Armor, Weapons, Robots, etc.)
		bindDirectFormType.operator()<Mod>("OMOD");

		// Bind ARMO ground/world models (MOD2 male/default + MOD4 female)
		for (const auto* armo : dh->GetFormArray<RE::TESObjectARMO>()) {
			if (!armo) {
				continue;
			}
			tryBindModel(armo, "ARMO", &armo->worldModel[0]);
			tryBindModel(armo, "ARMO", &armo->worldModel[1]);
		}

		// Bind WEAP base world model + optional 1st-person base model
		for (const auto* weap : dh->GetFormArray<RE::TESObjectWEAP>()) {
			if (!weap) {
				continue;
			}
			tryBindModel(weap, "WEAP", static_cast<const RE::TESModel*>(weap));
			if (weap->firstPersonModel) {
				tryBindModel(weap, "WEAP", weap->firstPersonModel);
			}
		}

		// Bind all other TESModel / BGSModelMaterialSwap-derived form types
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

		// Sort each bound model's rules by priority descending (stable to preserve config order on ties).
		for (auto& [key, vec] : g_boundTable) {
			std::stable_sort(vec.begin(), vec.end(), [](const BoundSwap& a_l, const BoundSwap& a_r) {
				return a_l.rule->priority > a_r.rule->priority;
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
						"  [UNBOUND] rule='{}' '{}' -> '{}' (1st: orig={} to={}) bound 0 forms",
						rulePtr->name,
						sw.fromDisplay,
						sw.to,
						sw.origHasFirstPerson,
						sw.toHasFirstPerson);
				} else {
					REX::INFO(
						"  [bound] rule='{}' '{}' -> '{}' (1st: orig={} to={} explicit={}) bindings={}",
						rulePtr->name,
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
			"ready: {} rule(s), {} bound model(s) ({} total bindings), {} live GetModel vtable(s) hooked, debugLog={}",
			g_rules.size(),
			g_boundTable.size(),
			totalBindings,
			g_vptrOriginals.size(),
			g_globalDebugLog);
	}

	// ------------------------------------------------------------------ F4SE messaging
	void OnMessage(F4SE::MessagingInterface::Message* a_msg)
	{
		switch (a_msg->type) {
		case F4SE::MessagingInterface::kGameDataReady:
			if (a_msg->data && !g_ready.load(std::memory_order_relaxed)) {
				LoadConfigsAndBind();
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
	data.PluginVersion({ 1, 0, 0, 0 });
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
	REX::INFO("loaded; waiting for game data");
	return true;
}
