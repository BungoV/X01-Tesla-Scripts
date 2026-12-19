// X01FramePaint 2.1 - Project Aegis power armor frame paint, fully native (F4SE, CommonLibF4).
//
// Replaces PowerArmorFrameInjectScript. Same behaviour, no Papyrus:
//  * Every parked power armor frame holds the paintable frame piece (Armor_PowerArmor_Frame), so the frame is drawn.
//    Done the moment a cell attaches / a frame loads, and on game load, instead of a 15 s Papyrus scan.
//    Frames whose 3D is already up are redrawn with the engine's own PA furniture sync (no Disable/Enable).
//  * Listed world frames (X01R_FramePaint_FrameRules) get their fixed paint once.
//  * NPCs in power armor get a piece, equipped, painted once by:
//      location rules (raider faction inside the location, or near its map marker), then faction rules (first match).
//  * The player in power armor without a piece gets one; out of power armor the piece is never worn.
//  * The piece is Non-Playable (never in Transfer, Pip-Boy, barter); it is made playable only while the power armor
//    station menu is built. If it still ends up in the player's inventory it goes straight back to its frame.
//  * "Painted once" state is kept in the F4SE co-save (no Papyrus save data). Saves from the Papyrus version keep
//    their paint: NPCs in Faction_PowerArmor_Frame_Painted and listed frames whose piece already has a paint count as done.
//
// Data (X01Remastered.esp, editable in the CK):
//   0x2400 X01R_FramePaint_Settings       [frame piece ARMO, location-rule faction (raiders)]
//   0x2401 X01R_FramePaint_FactionRules   [FLST rule: (Faction, paint OMOD)] in priority order
//   0x2402 X01R_FramePaint_LocationRules  [FLST rule: (Location, paint OMOD)]
//   0x2403 X01R_FramePaint_FrameRules     [FLST rule: (frame reference, paint OMOD)]

#include "F4SE/F4SE.h"
#include "RE/Fallout.h"

#include <cstring>
#include <format>
#include <fstream>
#include <atomic>
#include <chrono>
#include <iterator>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace std::literals;

namespace
{
	constexpr auto kPlugin = "X01Remastered.esp"sv;

	constexpr RE::TESFormID kSettingsList = 0x2400;
	constexpr RE::TESFormID kFactionRuleList = 0x2401;
	constexpr RE::TESFormID kLocationRuleList = 0x2402;
	constexpr RE::TESFormID kFrameRuleList = 0x2403;
	constexpr RE::TESFormID kLegacyPaintedFaction = 0x23B5;  // Faction_PowerArmor_Frame_Painted (Papyrus version)
	constexpr RE::TESFormID kKeywordAttachPaint = 0x237D;    // Keyword_AttachPoint_PowerArmor_Frame_Paint
	constexpr RE::TESFormID kStandardPaintMod = 0x2381;      // ObjectModification_PowerArmor_Frame_Paint_Standard
	constexpr RE::TESFormID kPaintMods[] = { 0x2381, 0x2384, 0x2388, 0x238C, 0x2390, 0x2394, 0x2398,
		0x239C, 0x23A0, 0x23A4, 0x23A8, 0x23AC, 0x23B0 };      // fallback list if attach-point keyword is absent
	constexpr RE::TESFormID kKeywordPAFurniture = 0x0003430B;  // FurnitureTypePowerArmor (Fallout4.esm)

	constexpr float kMarkerRadius = 5000.0f;  // raiders this close to a rule location's map marker count as inside
	constexpr std::uint32_t kSaveUID = 'X01F';
	constexpr std::uint32_t kSaveFrames = 'FRAM';
	constexpr std::uint32_t kSaveActors = 'ACTR';
	constexpr std::uint32_t kSaveVersion = 1;

	using Mod = RE::BGSMod::Attachment::Mod;

	struct Data
	{
		RE::TESObjectARMO*                              piece{ nullptr };
		RE::TESFaction*                                 raiders{ nullptr };
		RE::TESFaction*                                 legacyPainted{ nullptr };
		RE::BGSKeyword*                                 kwPAFurniture{ nullptr };
		Mod*                                            standard{ nullptr };
		RE::BGSMaterialSwap*                            standardSwap{ nullptr };  // resets swapped furniture back to base PowerArmorFrame.bgsm
		std::vector<Mod*>                               paints;  // all frame paints except Standard
		std::vector<std::pair<RE::TESFaction*, Mod*>>   factionRules;
		std::vector<std::pair<RE::BGSLocation*, Mod*>>  locationRules;
		std::unordered_map<RE::TESFormID, Mod*>         frameRules;
	} g;

	// "painted once" state, saved in the co-save
	std::mutex                        g_stateLock;
	std::unordered_set<RE::TESFormID> g_doneFrames;
	std::unordered_set<RE::TESFormID> g_doneActors;

	bool g_ready = false;
	std::uint32_t g_loadGen{ 0 };  // bumped on every load; stale delayed passes drop out
	struct DelayedLoadPass
	{
		std::uint32_t gen{ 0 };
		int stage{ 0 };  // 0 = idle, 1 = waiting for LoadingMenu to close, 2 = 500ms, 3 = 2500ms
		std::chrono::steady_clock::time_point deadline{};
	} g_loadPass;

	// ------------------------------------------------------------------ engine calls not wrapped by CommonLibF4
	// Checked against Fallout4.exe 1.11.240 (Address Library IDs).

	// Core of Papyrus ObjectReference.AttachModToInventoryItem; vm/stackID are only used for error logging.
	bool AttachModToInventoryItem(RE::TESObjectREFR* a_ref, RE::TESForm* a_item, Mod* a_mod)
	{
		using func_t = bool (*)(RE::BSScript::IVirtualMachine*, std::uint32_t, RE::TESObjectREFR*, RE::TESForm*, Mod*, bool);
		static REL::Relocation<func_t> func{ REL::ID(2254249) };
		auto vm = RE::GameVM::GetSingleton() ? RE::GameVM::GetSingleton()->GetVM().get() : nullptr;
		return vm && func(vm, 0, a_ref, a_item, a_mod, true);
	}

	// Papyrus ObjectReference.IsFurnitureInUse native (reads only self + flag).
	bool IsFurnitureInUse(RE::TESObjectREFR* a_ref)
	{
		using func_t = bool (*)(void*, std::uint32_t, RE::TESObjectREFR*, bool);
		static REL::Relocation<func_t> func{ REL::ID(2253475) };
		return func(nullptr, 0, a_ref, false);
	}

	// BGSModelMaterialSwap::Apply (verified 1.11.240: ID 2189271, RVA 0x00256060)
	void ApplyMaterialSwap(RE::NiAVObject* a_root, RE::BGSMaterialSwap* a_swap)
	{
		if (!a_root || !a_swap) return;
		using func_t = void (*)(RE::NiAVObject*, RE::BGSMaterialSwap*, float, float, void*);
		static REL::Relocation<func_t> func{ REL::ID(2189271) };
		func(a_root, a_swap, -1.0f, -1.0f, nullptr);
	}

	RE::BGSMaterialSwap* SwapOfMod(const Mod* a_mod)
	{
		if (!a_mod) return nullptr;
		RE::BGSMod::Container::Data data{};
		static_cast<const RE::BGSMod::Container*>(a_mod)->GetData(&data);
		for (std::uint32_t i = 0; i < data.propertyModCount; ++i) {
			const auto& pm = data.propertyMods[i];
			if (pm.type == RE::BGSMod::Property::TYPE::kForm && pm.data.form) {
				if (auto* mswp = pm.data.form->As<RE::BGSMaterialSwap>()) return mswp;
			}
		}
		return nullptr;
	}

	RE::BGSMaterialSwap* SwapFromExtra(RE::BGSObjectInstanceExtra* a_extra)
	{
		if (a_extra) {
			for (auto* mod : g.paints) {
				if (mod && a_extra->HasMod(*mod)) {
					if (auto* mswp = SwapOfMod(mod)) return mswp;
				}
			}
		}
		return g.standardSwap;
	}

	RE::BGSMaterialSwap* FramePaintSwap(RE::TESObjectREFR* a_frame, RE::BGSInventoryItem* a_tempItem = nullptr)
	{
		if (a_tempItem && a_tempItem->object == g.piece && a_tempItem->stackData) {
			auto* extra = a_tempItem->stackData->extra ? a_tempItem->stackData->extra->GetByType<RE::BGSObjectInstanceExtra>() : nullptr;
			return SwapFromExtra(extra);
		}
		RE::BGSMaterialSwap* result = g.standardSwap;
		if (auto list = a_frame ? a_frame->inventoryList : nullptr) {
			RE::BSAutoReadLock l{ list->rwLock };
			list->ForEachStack(
				[](RE::BGSInventoryItem& a_item) { return a_item.object == g.piece; },
				[&](RE::BGSInventoryItem&, RE::BGSInventoryItem::Stack& a_stack) {
					auto* extra = a_stack.extra ? a_stack.extra->GetByType<RE::BGSObjectInstanceExtra>() : nullptr;
					result = SwapFromExtra(extra);
					return false;
				});
		}
		return result;
	}

	void ApplyFurniturePaint(RE::TESObjectREFR* a_frame, RE::BGSInventoryItem* a_tempItem = nullptr)
	{
		if (!g_ready || !a_frame || !g.piece) return;
		auto* root = a_frame->Get3D();
		if (!root) return;
		if (auto* swap = FramePaintSwap(a_frame, a_tempItem)) {
			ApplyMaterialSwap(root, swap);
		}
	}

	// Hook PowerArmor::SyncFurnitureVisualsToInventory (ID 2219453, RVA 0x0098C470 on 1.11.240).
	// First 14 bytes have zero RIP-relative instructions: 48 8b c4 | 44 88 48 20 | 4c 89 40 18 | 88 50 10.
	using SyncFurn_t = void (*)(RE::TESObjectREFR*, bool, RE::BGSInventoryItem*, bool);
	SyncFurn_t g_origSyncFurn{ nullptr };

	std::mutex                                          g_syncSeqLock;
	std::unordered_map<RE::TESFormID, std::uint64_t>    g_syncPaintSeq;

	void SetRefMaterialSwap(RE::TESObjectREFR* a_ref, RE::BGSMaterialSwap* a_swap)
	{
		if (!a_ref || !a_ref->extraList) return;
		if (auto* ex = a_ref->extraList->GetByType<RE::ExtraMaterialSwap>()) {
			ex->swap = a_swap;
		} else if (a_swap) {
			if (auto* created = new RE::ExtraMaterialSwap()) {
				created->swap = a_swap;
				a_ref->extraList->AddExtra(created);
			}
		}
	}

	void LogFrameMats(RE::NiAVObject* a_obj, const char* a_tag, int& a_budget, bool a_clearPasses = false)
	{
		if (!a_obj || a_budget <= 0) return;
		if (auto* geom = a_obj->IsGeometry()) {
			if (auto* prop = static_cast<RE::BSShaderProperty*>(geom->properties[1].get())) {
				const char* nm = prop->name.c_str();
				if (nm && *nm && (std::strstr(nm, "Frame") || std::strstr(nm, "frame") || std::strstr(nm, "PA"))) {
					if (a_clearPasses) {
						prop->DoClearRenderPasses();
						prop->lastRenderPassState = 0x7FFFFFFF;
					}
					const char* diff = "<null>";
					bool hasRTex = false;
					if (auto* mat = static_cast<RE::BSLightingShaderMaterialBase*>(prop->material)) {
						if (mat->diffuseTexture) {
							diff = mat->diffuseTexture->name.c_str();
							hasRTex = (mat->diffuseTexture->rendererTexture != nullptr);
						}
					}
					REX::INFO("  [{}] geom='{}' culled={} mat='{}' diff='{}' rtex={}",
						a_tag, a_obj->name.c_str(), (geom->flags.flags & 1ull) != 0, nm, diff ? diff : "<empty>", hasRTex);
					--a_budget;
				}
			}
		}
		if (auto* node = a_obj->IsNode()) {
			for (auto& ch : node->children) {
				if (ch) LogFrameMats(ch.get(), a_tag, a_budget, a_clearPasses);
			}
		}
	}

	void ForceResetFramePropName(RE::NiAVObject* a_obj, bool a_toSentinel)
	{
		if (!a_obj) return;
		static const RE::BSFixedString kBaseFrame{ "Materials\\actors\\powerarmor\\frame\\PowerArmorFrame.bgsm" };
		static const RE::BSFixedString kSentFrame{ "Materials\\__reset_pa_frame.bgsm" };
		if (auto* geom = a_obj->IsGeometry()) {
			if (auto* prop = static_cast<RE::BSShaderProperty*>(geom->properties[1].get())) {
				if (a_toSentinel) {
					if (prop->name == kBaseFrame) prop->name = kSentFrame;
				} else {
					if (prop->name == kSentFrame) prop->name = kBaseFrame;
				}
			}
		}
		if (auto* node = a_obj->IsNode()) {
			for (auto& ch : node->children) {
				if (ch) ForceResetFramePropName(ch.get(), a_toSentinel);
			}
		}
	}

	void ApplyFrameSwapPair(RE::TESObjectREFR* a_ref, RE::BGSMaterialSwap* a_swap)
	{
		if (!a_ref || !a_swap) return;
		auto* root = a_ref->Get3D();
		if (!root) return;
		static std::unordered_map<RE::TESFormID, RE::TESFormID> s_lastLoggedSwap;
		const bool logDetail = (s_lastLoggedSwap[a_ref->GetFormID()] != a_swap->GetFormID());
		if (logDetail) {
			s_lastLoggedSwap[a_ref->GetFormID()] = a_swap->GetFormID();
			int b1 = 6;
			REX::INFO("Applying MSWP {:08X} to {:08X} (entries={}):", a_swap->GetFormID(), a_ref->GetFormID(), a_swap->swapMap.size());
			LogFrameMats(root, "before", b1, false);
		}
		if (a_swap == g.standardSwap) {
			// BGSModelMaterialSwap::Apply skips in==out, so use sentinel name to force reload of base PowerArmorFrame.bgsm
			ForceResetFramePropName(root, true);
			ApplyMaterialSwap(root, g.standardSwap);
			ForceResetFramePropName(root, false);
		} else {
			ApplyMaterialSwap(root, a_swap);
		}
		int b2 = logDetail ? 6 : 0;
		if (logDetail) {
			LogFrameMats(root, "after", b2, true);
		} else {
			int dummy = 6;
			// still clear render passes on frame geometry
			std::function<void(RE::NiAVObject*)> clearFn = [&](RE::NiAVObject* a_o) {
				if (!a_o || dummy <= 0) return;
				if (auto* geom = a_o->IsGeometry()) {
					if (auto* prop = static_cast<RE::BSShaderProperty*>(geom->properties[1].get())) {
						const char* nm = prop->name.c_str();
						if (nm && *nm && (std::strstr(nm, "Frame") || std::strstr(nm, "frame") || std::strstr(nm, "PA"))) {
							prop->DoClearRenderPasses();
							prop->lastRenderPassState = 0x7FFFFFFF;
							--dummy;
						}
					}
				}
				if (auto* node = a_o->IsNode()) {
					for (auto& ch : node->children) {
						if (ch) clearFn(ch.get());
					}
				}
			};
			clearFn(root);
		}
	}

	void HookSyncFurnitureVisuals(RE::TESObjectREFR* a_furniture, bool a_force3DUpdate, RE::BGSInventoryItem* a_tempItemToAdd, bool a_hideCore)
	{
		RE::BGSMaterialSwap* preSwap = (g_ready && a_furniture && g.piece) ? FramePaintSwap(a_furniture, a_tempItemToAdd) : nullptr;
		if (preSwap) {
			SetRefMaterialSwap(a_furniture, preSwap);
		}
		g_origSyncFurn(a_furniture, a_force3DUpdate, a_tempItemToAdd, a_hideCore);
		if (!g_ready || !a_furniture || !g.piece) return;
		auto* swap = preSwap ? preSwap : FramePaintSwap(a_furniture, a_tempItemToAdd);
		const auto fid = a_furniture->GetFormID();
		REX::INFO("SyncFurn: ref={:08X} force={} temp={} swap={:08X}",
			fid, a_force3DUpdate, a_tempItemToAdd != nullptr, swap ? swap->GetFormID() : 0u);
		if (!swap) return;
		const auto handle = a_furniture->GetHandle();
		const auto gen = g_loadGen;
		std::uint64_t seq = 0;
		{
			std::scoped_lock l{ g_syncSeqLock };
			seq = ++g_syncPaintSeq[fid];
		}
		auto isLatest = [fid, gen, seq]() {
			if (!g_ready || g_loadGen != gen) return false;
			std::scoped_lock l{ g_syncSeqLock };
			auto it = g_syncPaintSeq.find(fid);
			return it != g_syncPaintSeq.end() && it->second == seq;
		};
		auto applyNow = [handle, swap, isLatest]() {
			if (!isLatest()) return;
			if (auto ref = handle.get()) {
				ApplyFrameSwapPair(ref.get(), swap);
			}
		};
		if (auto* tasks = F4SE::GetTaskInterface()) {
			tasks->AddTask(applyNow);
		}
		std::thread([applyNow, isLatest]() {
			std::this_thread::sleep_for(std::chrono::milliseconds(250));
			if (!isLatest()) return;
			if (auto* tasks = F4SE::GetTaskInterface()) {
				tasks->AddTask(applyNow);
			}
		}).detach();
	}

	bool InstallSyncFurnitureHook()
	{
		constexpr std::size_t kStolen = 14;
		REL::Relocation<std::uintptr_t> target{ RE::ID::PowerArmor::SyncFurnitureVisualsToInventory };
		const auto addr = target.address();
		const auto* bytes = reinterpret_cast<const std::uint8_t*>(addr);
		if (bytes[0] != 0x48 || bytes[1] != 0x8B || bytes[2] != 0xC4) {
			REX::WARN("SyncFurnitureVisualsToInventory prologue mismatch ({:02X} {:02X} {:02X}): MSWP hook skipped", bytes[0], bytes[1], bytes[2]);
			return false;
		}
		auto& tramp = REL::GetTrampoline();
		auto* stub = static_cast<std::uint8_t*>(tramp.allocate(kStolen + 14));
		std::memcpy(stub, bytes, kStolen);
		stub[kStolen + 0] = 0xFF;
		stub[kStolen + 1] = 0x25;
		std::uint32_t zero = 0;
		std::memcpy(stub + kStolen + 2, &zero, 4);
		const std::uintptr_t retAddr = addr + kStolen;
		std::memcpy(stub + kStolen + 6, &retAddr, 8);
		g_origSyncFurn = reinterpret_cast<SyncFurn_t>(stub);

		std::array<std::uint8_t, kStolen> patch{};
		patch[0] = 0xFF;
		patch[1] = 0x25;
		std::memcpy(patch.data() + 2, &zero, 4);
		const std::uintptr_t hookAddr = reinterpret_cast<std::uintptr_t>(&HookSyncFurnitureVisuals);
		std::memcpy(patch.data() + 6, &hookAddr, 8);
		REL::WriteSafeData(addr, patch);
		REX::INFO("hooked PowerArmor::SyncFurnitureVisualsToInventory for parked frame MSWP");
		return true;
	}

	// ------------------------------------------------------------------ helpers
	template <class T>
	T* Lookup(RE::TESFormID a_local)
	{
		auto dh = RE::TESDataHandler::GetSingleton();
		return dh ? dh->LookupForm<T>(a_local, kPlugin) : nullptr;
	}

	std::vector<RE::TESForm*> Forms(const RE::BGSListForm* a_list)
	{
		std::vector<RE::TESForm*> out;
		if (a_list) {
			for (auto f : a_list->arrayOfForms) {
				out.push_back(f);
			}
		}
		return out;
	}

	bool IsPAFrame(RE::TESObjectREFR* a_ref)
	{
		if (!a_ref || !g.kwPAFurniture) {
			return false;
		}
		auto base = a_ref->GetObjectReference();
		auto furn = base ? base->As<RE::TESFurniture>() : nullptr;
		return furn && furn->HasKeyword(g.kwPAFurniture);
	}

	std::uint32_t PieceCount(RE::TESObjectREFR* a_ref)
	{
		return a_ref ? a_ref->GetInventoryObjectCount(g.piece) : 0;
	}

	// Visit the stacks of the frame piece in a reference's inventory (locks the list).
	template <class F>
	void ForPieceStacks(RE::TESObjectREFR* a_ref, F&& a_fn)
	{
		auto list = a_ref ? a_ref->inventoryList : nullptr;
		if (!list) {
			return;
		}
		RE::BSAutoReadLock l{ list->rwLock };
		list->ForEachStack(
			[](RE::BGSInventoryItem& a_item) { return a_item.object == g.piece; },
			[&](RE::BGSInventoryItem&, RE::BGSInventoryItem::Stack& a_stack) { return a_fn(a_stack); });
	}

	bool PieceEquipped(RE::TESObjectREFR* a_ref)
	{
		bool equipped = false;
		ForPieceStacks(a_ref, [&](RE::BGSInventoryItem::Stack& a_stack) {
			equipped = a_stack.IsEquipped();
			return !equipped;
		});
		return equipped;
	}

	bool PieceHasPaint(RE::TESObjectREFR* a_ref)  // any paint other than Standard
	{
		bool painted = false;
		ForPieceStacks(a_ref, [&](RE::BGSInventoryItem::Stack& a_stack) {
			auto extra = a_stack.extra ? a_stack.extra->GetByType<RE::BGSObjectInstanceExtra>() : nullptr;
			if (extra) {
				for (auto mod : g.paints) {
					if (extra->HasMod(*mod)) {
						painted = true;
						break;
					}
				}
			}
			return !painted;
		});
		return painted;
	}

	void AddPiece(RE::TESObjectREFR* a_ref)
	{
		a_ref->AddObjectToContainer(g.piece, nullptr, 1, nullptr, RE::ITEM_REMOVE_REASON::kNone);
	}

	void Equip(RE::Actor* a_actor)
	{
		if (auto mgr = RE::ActorEquipManager::GetSingleton()) {
			mgr->EquipObject(a_actor, RE::BGSObjectInstance(g.piece, nullptr), 0, 1, nullptr, false, true, false, true, false);
		}
	}

	void Unequip(RE::Actor* a_actor)
	{
		if (auto mgr = RE::ActorEquipManager::GetSingleton()) {
			RE::BGSObjectInstance inst(g.piece, nullptr);
			mgr->UnequipObject(a_actor, &inst, 1, nullptr, 0, false, true, false, true, nullptr);
		}
	}

	void Redraw(RE::TESObjectREFR* a_frame)
	{
		if (a_frame && a_frame->Get3D()) {
			RE::PowerArmor::SyncFurnitureVisualsToInventory(a_frame, true, nullptr, false);
			if (!g_origSyncFurn) {
				ApplyFurniturePaint(a_frame);
			}
		}
	}

	RE::TESWorldSpace* WorldOf(RE::TESObjectREFR* a_ref)
	{
		auto cell = a_ref ? a_ref->GetParentCell() : nullptr;
		return cell && cell->IsExterior() ? cell->worldSpace : nullptr;
	}

	bool InOrNearLocation(RE::Actor* a_actor, RE::BGSLocation* a_loc)
	{
		auto cur = a_actor->GetCurrentLocation();
		if (cur && (cur == a_loc || a_loc->IsChild(cur))) {
			return true;
		}
		// the exterior around a place is often outside its location (Dunwich Borers): use the location's map marker
		auto marker = a_loc->worldLocMarker.get();
		auto world = WorldOf(a_actor);
		if (!marker || !world || WorldOf(marker.get()) != world) {
			return false;
		}
		return a_actor->GetPosition().GetDistance(marker->GetPosition()) < kMarkerRadius;
	}

	Mod* PickPaint(RE::Actor* a_actor, bool* a_byLocation = nullptr)
	{
		if (g.raiders && a_actor->IsInFaction(g.raiders)) {
			for (auto& [loc, mod] : g.locationRules) {
				if (InOrNearLocation(a_actor, loc)) {
					if (a_byLocation) {
						*a_byLocation = true;
					}
					return mod;
				}
			}
		}
		for (auto& [fac, mod] : g.factionRules) {
			if (a_actor->IsInFaction(fac)) {
				return mod;
			}
		}
		return nullptr;
	}

	bool Done(std::unordered_set<RE::TESFormID>& a_set, RE::TESFormID a_id)
	{
		std::scoped_lock l{ g_stateLock };
		return a_set.contains(a_id);
	}

	void MarkDone(std::unordered_set<RE::TESFormID>& a_set, RE::TESFormID a_id)
	{
		std::scoped_lock l{ g_stateLock };
		a_set.insert(a_id);
	}

	// ------------------------------------------------------------------ the rules
	void EnsureFrame(RE::TESObjectREFR* a_frame, bool a_forceRedraw = false)
	{
		if (!a_frame || a_frame->IsDisabled() || a_frame->IsDeleted() || !IsPAFrame(a_frame)) {
			return;
		}
		if (IsFurnitureInUse(a_frame)) {
			return;  // occupied or reserved
		}
		// the frame the player is wearing is empty while worn (its piece is on the player): never refill it
		if (auto player = RE::PlayerCharacter::GetSingleton(); player && RE::PowerArmor::ActorInPowerArmor(*player)) {
			if (player->lastUsedPowerArmor.get().get() == a_frame) {
				return;
			}
		}
		bool changed = false;
		if (PieceCount(a_frame) == 0) {
			AddPiece(a_frame);
			changed = true;
			REX::DEBUG("frame {:08X}: piece added", a_frame->GetFormID());
		}
		// listed world frame: fixed paint once (an existing paint from an older save is kept)
		auto rule = g.frameRules.find(a_frame->GetFormID());
		if (rule != g.frameRules.end() && !Done(g_doneFrames, a_frame->GetFormID())) {
			bool painted = !changed && PieceHasPaint(a_frame);
			if (!painted) {
				if (AttachModToInventoryItem(a_frame, g.piece, rule->second)) {
					REX::INFO("frame {:08X}: painted {:08X}", a_frame->GetFormID(), rule->second->GetFormID());
					changed = true;
					painted = true;
				}
			}
			if (painted) {
				MarkDone(g_doneFrames, a_frame->GetFormID());
			}
		}
		if (changed || a_forceRedraw) {
			Redraw(a_frame);
		}
	}

	void EnsureActor(RE::Actor* a_actor)
	{
		if (!a_actor || a_actor->IsDisabled() || a_actor->IsDeleted() || a_actor->IsDead(false)) {
			return;
		}
		const bool isPlayer = a_actor == RE::PlayerCharacter::GetSingleton();
		if (!RE::PowerArmor::ActorInPowerArmor(*a_actor)) {
			if (isPlayer && PieceEquipped(a_actor)) {
				Unequip(a_actor);  // out of power armor but still wearing it
			}
			return;
		}
		bool fresh = false;
		if (PieceCount(a_actor) == 0) {
			AddPiece(a_actor);
			fresh = true;
		}
		if (!isPlayer && !Done(g_doneActors, a_actor->GetFormID())) {
			// Papyrus-era NPCs (marker faction) keep their paint, except raiders at a rule location that were
			// painted by faction before the location rule existed: repaint those once.
			bool legacy = !fresh && g.legacyPainted && a_actor->IsInFaction(g.legacyPainted);
			bool byLocation = false;
			Mod* paint = PickPaint(a_actor, &byLocation);
			bool done = true;
			if (paint && (!legacy || byLocation)) {
				bool wasEquipped = PieceEquipped(a_actor);
				if (wasEquipped) {
					Unequip(a_actor);
				}
				bool ok = AttachModToInventoryItem(a_actor, g.piece, paint);
				REX::INFO("actor {:08X}: paint {:08X} ({}) ok={}", a_actor->GetFormID(), paint->GetFormID(), byLocation ? "location" : "faction", ok);
				done = ok;
			}
			if (done) {
				MarkDone(g_doneActors, a_actor->GetFormID());
			}
		}
		if (!PieceEquipped(a_actor)) {
			Equip(a_actor);
		}
	}

	void EnsureRef(RE::TESObjectREFR* a_ref, bool a_forceRedraw = false)
	{
		if (!g_ready || !a_ref) {
			return;
		}
		if (auto actor = a_ref->As<RE::Actor>()) {
			EnsureActor(actor);
		} else {
			EnsureFrame(a_ref, a_forceRedraw);
		}
	}

	// a_redrawFrames: rebuild every loaded frame's visuals from its inventory even when nothing changed.
	// Needed after a load: when a save is loaded from inside the game, the engine builds a frame's 3D before the
	// frame's inventory is restored, so the piece is in the frame but not drawn (loading from the main menu
	// happens to restore them in the other order).
	void EnsureAllLoaded(const char* a_why, bool a_redrawFrames = false)
	{
		if (!g_ready) {
			return;
		}
		std::uint32_t n = 0, drawn = 0;
		if (auto tes = RE::TES::GetSingleton()) {
			tes->ForEachReference([&](RE::TESObjectREFR* a_ref) {
				if (a_ref && (a_ref->As<RE::Actor>() || IsPAFrame(a_ref))) {
					const bool frame = a_redrawFrames && !a_ref->As<RE::Actor>() && a_ref->Get3D();
					EnsureRef(a_ref, frame);
					++n;
					drawn += frame;
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		REX::INFO("{}: checked {} frames/actors{}", a_why, n, a_redrawFrames ? std::format(", redrew {} frames", drawn) : std::string());
	}

	// After a load: one pass right away, then two more once the loading screen is gone (frames whose 3D or
	// inventory arrive late). Driven from the main-thread permanent task (no detached threads).
	void AfterLoad()
	{
		const auto gen = ++g_loadGen;
		if (auto tasks = F4SE::GetTaskInterface()) {
			tasks->AddTask([gen]() {
				if (g_loadGen != gen) return;
				EnsureAllLoaded("game loaded", true);
				g_loadPass = { gen, 1, std::chrono::steady_clock::now() + std::chrono::seconds(60) };
			});
		}
	}

	void TickAfterLoad()
	{
		if (g_loadPass.stage == 0 || g_loadPass.gen != g_loadGen) {
			g_loadPass.stage = 0;
			return;
		}
		const auto now = std::chrono::steady_clock::now();
		if (g_loadPass.stage == 1) {
			static const RE::BSFixedString loading{ "LoadingMenu" };
			auto ui = RE::UI::GetSingleton();
			if ((ui && !ui->GetMenuOpen(loading)) || now >= g_loadPass.deadline) {
				g_loadPass.stage = 2;
				g_loadPass.deadline = now + std::chrono::milliseconds(500);
			}
		} else if (g_loadPass.stage == 2 && now >= g_loadPass.deadline) {
			EnsureAllLoaded("after load", true);
			g_loadPass.stage = 3;
			g_loadPass.deadline = now + std::chrono::milliseconds(2500);
		} else if (g_loadPass.stage == 3 && now >= g_loadPass.deadline) {
			EnsureAllLoaded("after load", true);
			g_loadPass.stage = 0;
		}
	}

	RE::TESObjectREFR* NearestFrameWithoutPiece(RE::Actor* a_player)
	{
		RE::TESObjectREFR* best = nullptr;
		float bestDist = 1024.0f;
		if (auto tes = RE::TES::GetSingleton()) {
			tes->ForEachReference([&](RE::TESObjectREFR* a_ref) {
				if (a_ref && !a_ref->IsDisabled() && !a_ref->IsDeleted() && IsPAFrame(a_ref) && PieceCount(a_ref) == 0) {
					const float d = a_player->GetPosition().GetDistance(a_ref->GetPosition());
					if (d < bestDist) {
						bestDist = d;
						best = a_ref;
					}
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		return best;
	}

	// Cheap filter used inside event sinks: actors and power armor frames only.
	bool Interesting(RE::TESObjectREFR* a_ref)
	{
		return a_ref && (a_ref->GetFormType() == RE::ENUM_FORM_ID::kACHR || IsPAFrame(a_ref));
	}

	// Work from event sinks is deferred to the main-thread task queue (never re-enter the engine mid-dispatch).
	void Queue(RE::TESFormID a_id, bool a_forceRedraw = false)
	{
		if (auto tasks = F4SE::GetTaskInterface()) {
			tasks->AddTask([a_id, a_forceRedraw]() {
				auto form = RE::TESForm::GetFormByID(a_id);
				auto ref = form ? form->As<RE::TESObjectREFR>() : nullptr;
				EnsureRef(ref, a_forceRedraw && ref && ref->Get3D());
			});
		}
	}

	// ------------------------------------------------------------------ station visibility
	void SetPiecePlayable(bool a_playable, const char* a_why)
	{
		if (!g.piece) {
			return;
		}
		const bool was = !(g.piece->formFlags & 4);
		if (a_playable) {
			g.piece->formFlags &= ~4u;
		} else {
			g.piece->formFlags |= 4u;
		}
		if (was != a_playable) {
			REX::DEBUG("frame piece -> {} ({})", a_playable ? "playable" : "non-playable", a_why);
		}
	}

	using MenuCreate = RE::IMenu* (*)(const RE::UIMessage&);
	MenuCreate g_origPA, g_origContainer, g_origBarter, g_origPipboy;
	RE::IMenu* CreatePA(const RE::UIMessage& a_msg) { SetPiecePlayable(true, "PowerArmorModMenu"); return g_origPA(a_msg); }
	RE::IMenu* CreateContainer(const RE::UIMessage& a_msg) { SetPiecePlayable(false, "ContainerMenu"); return g_origContainer(a_msg); }
	RE::IMenu* CreateBarter(const RE::UIMessage& a_msg) { SetPiecePlayable(false, "BarterMenu"); return g_origBarter(a_msg); }
	RE::IMenu* CreatePipboy(const RE::UIMessage& a_msg) { SetPiecePlayable(false, "PipboyMenu"); return g_origPipboy(a_msg); }

	void WrapMenus()
	{
		struct Entry
		{
			std::string_view name;
			MenuCreate*      orig;
			MenuCreate       wrap;
		};
		const Entry entries[] = {
			{ "PowerArmorModMenu"sv, &g_origPA, CreatePA },
			{ "ContainerMenu"sv, &g_origContainer, CreateContainer },
			{ "BarterMenu"sv, &g_origBarter, CreateBarter },
			{ "PipboyMenu"sv, &g_origPipboy, CreatePipboy },
		};
		auto ui = RE::UI::GetSingleton();
		if (!ui) {
			REX::WARN("UI not ready; menus not wrapped");
			return;
		}
		std::uint32_t found = 0;
		for (auto& [name, entry] : ui->menuMap) {
			for (auto& e : entries) {
				if (_stricmp(name.c_str(), e.name.data()) != 0) {
					continue;
				}
				if (entry.create != e.wrap && entry.create) {
					*e.orig = entry.create;
					entry.create = e.wrap;
					REX::INFO("wrapped {}", e.name);
				}
				++found;
			}
		}
		if (found != std::size(entries)) {
			REX::WARN("only {} of {} menus found", found, std::size(entries));
		}
	}

	// ------------------------------------------------------------------ events
	std::mutex                        g_returnLock;
	std::unordered_set<RE::TESFormID> g_redrawOnMenuClose;

	class Sinks :
		public RE::BSTEventSink<RE::TESCellAttachDetachEvent>,
		public RE::BSTEventSink<RE::TESObjectLoadedEvent>,
		public RE::BSTEventSink<RE::TESFurnitureEvent>,
		public RE::BSTEventSink<RE::TESContainerChangedEvent>,
		public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		static Sinks* Get()
		{
			static Sinks s;
			return &s;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESCellAttachDetachEvent& a_event, RE::BSTEventSource<RE::TESCellAttachDetachEvent>*) override
		{
			if (g_ready && a_event.isAttaching && Interesting(a_event.refr.get())) {
				Queue(a_event.refr->GetFormID());
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESObjectLoadedEvent& a_event, RE::BSTEventSource<RE::TESObjectLoadedEvent>*) override
		{
			if (g_ready && a_event.loaded) {
				auto form = RE::TESForm::GetFormByID(a_event.formID);
				if (Interesting(form ? form->As<RE::TESObjectREFR>() : nullptr)) {
					Queue(a_event.formID, true);  // 3D just built: draw the piece even if it was already there
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		// PA entry fires the furniture EXIT, PA exit the furniture ENTER: check both sides once the engine has moved the piece
		RE::BSEventNotifyControl ProcessEvent(const RE::TESFurnitureEvent& a_event, RE::BSTEventSource<RE::TESFurnitureEvent>*) override
		{
			if (a_event.actor && a_event.targetFurniture && IsPAFrame(a_event.targetFurniture.get())) {
				const auto actorID = a_event.actor->GetFormID();
				const auto frameID = a_event.targetFurniture->GetFormID();
				if (auto tasks = F4SE::GetTaskInterface()) {
					tasks->AddTask([actorID, frameID]() {
						auto actor = RE::TESForm::GetFormByID<RE::Actor>(actorID);
						auto frame = RE::TESForm::GetFormByID<RE::TESObjectREFR>(frameID);
						if (actor && RE::PowerArmor::ActorInPowerArmor(*actor)) {
							EnsureActor(actor);  // entered: the frame's piece was moved over (or one is created)
						} else if (frame) {
							EnsureFrame(frame);  // left: piece moved back (or one is created)
							if (actor) {
								EnsureActor(actor);
							}
						}
					});
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		// The piece left a frame for the player outside power armor (station remove, take-all, other mods): send it back.
		// Also redraw a frame if the player placed a piece back into it by hand while in a menu.
		RE::BSEventNotifyControl ProcessEvent(const RE::TESContainerChangedEvent& a_event, RE::BSTEventSource<RE::TESContainerChangedEvent>*) override
		{
			if (!g.piece || a_event.baseObjectFormID != g.piece->GetFormID()) {
				return RE::BSEventNotifyControl::kContinue;
			}
			if (a_event.oldContainerFormID == 0x14 && a_event.newContainerFormID && a_event.newContainerFormID != 0x14) {
				if (auto ui = RE::UI::GetSingleton(); ui && ui->menuMode) {
					const auto dest = a_event.newContainerFormID;
					if (auto tasks = F4SE::GetTaskInterface()) {
						tasks->AddTask([dest]() {
							auto frame = RE::TESForm::GetFormByID<RE::TESObjectREFR>(dest);
							if (frame && IsPAFrame(frame)) {
								std::scoped_lock l{ g_returnLock };
								g_redrawOnMenuClose.insert(dest);
							}
						});
					}
				}
				return RE::BSEventNotifyControl::kContinue;
			}
			if (a_event.newContainerFormID != 0x14) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const auto from = a_event.oldContainerFormID;
			if (auto tasks = F4SE::GetTaskInterface()) {
				tasks->AddTask([from]() {
					auto player = RE::PlayerCharacter::GetSingleton();
					if (!player || RE::PowerArmor::ActorInPowerArmor(*player)) {
						return;
					}
					const auto n = PieceCount(player);
					if (n == 0) {
						return;
					}
					auto frame = from ? RE::TESForm::GetFormByID<RE::TESObjectREFR>(from) : nullptr;
					if (!frame || !IsPAFrame(frame)) {
						frame = NearestFrameWithoutPiece(player);
					}
					if (!frame) {
						return;
					}
					if (PieceEquipped(player)) {
						Unequip(player);
					}
					RE::TESObjectREFR::RemoveItemData data(g.piece, static_cast<std::int32_t>(n));
					data.reason = RE::ITEM_REMOVE_REASON::kStoreContainer;
					data.otherContainer = frame;
					player->RemoveItem(data);
					const auto targetID = frame->GetFormID();
					REX::INFO("frame piece taken from {:08X}: returned to {:08X}", from, targetID);
					{
						std::scoped_lock l{ g_returnLock };
						g_redrawOnMenuClose.insert(targetID);
					}
					if (!RE::UI::GetSingleton() || !RE::UI::GetSingleton()->menuMode) {
						Redraw(frame);
					}
				});
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent& a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
		{
			if (a_event.opening) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const auto name = a_event.menuName.c_str();
			const bool pa = name && _stricmp(name, "PowerArmorModMenu") == 0;
			if (pa) {
				SetPiecePlayable(false, "PowerArmorModMenu closed");
				if (auto tasks = F4SE::GetTaskInterface()) {
					tasks->AddTask([]() { EnsureAllLoaded("PowerArmorModMenu closed", true); });
				}
			}
			if (pa || (name && _stricmp(name, "ContainerMenu") == 0)) {
				std::vector<RE::TESFormID> ids;
				{
					std::scoped_lock l{ g_returnLock };
					ids.assign(g_redrawOnMenuClose.begin(), g_redrawOnMenuClose.end());
					g_redrawOnMenuClose.clear();
				}
				if (!ids.empty()) {
					if (auto tasks = F4SE::GetTaskInterface()) {
						tasks->AddTask([ids]() {
							for (auto id : ids) {
								Redraw(RE::TESForm::GetFormByID<RE::TESObjectREFR>(id));
							}
						});
					}
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};

	// ------------------------------------------------------------------ frame rules straight from the plugin file
	// The game drops non-persistent placed references from FormLists while loading, so most entries of
	// X01R_FramePaint_FrameRules (placed world frames) never reach the runtime list. The rule only needs the frame's
	// form ID, so the list is read from X01Remastered.esp on disk and the IDs mapped to the current load order.
	std::uint32_t LoadFrameRulesFromFile()
	{
		auto dh = RE::TESDataHandler::GetSingleton();
		if (!dh) {
			return 0;
		}
		const std::string path = "Data\\"s + std::string(kPlugin);
		std::ifstream in(path, std::ios::binary);
		if (!in) {
			REX::WARN("frame rules: could not open {} - using the game's copy of the list", path);
			return 0;
		}
		std::vector<std::uint8_t> d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		auto u32 = [&](std::size_t o) { std::uint32_t v; std::memcpy(&v, d.data() + o, 4); return v; };
		auto u16 = [&](std::size_t o) { std::uint16_t v; std::memcpy(&v, d.data() + o, 2); return v; };
		if (d.size() < 24 || std::memcmp(d.data(), "TES4", 4) != 0) {
			REX::WARN("frame rules: {} is not a plugin file", path);
			return 0;
		}
		// masters (file-local form IDs: high byte = master index, masters.size() = this file)
		std::vector<std::string> masters;
		const std::size_t headerEnd = 24 + u32(4);
		for (std::size_t q = 24; q + 6 <= headerEnd && headerEnd <= d.size();) {
			const auto sz = u16(q + 4);
			if (std::memcmp(d.data() + q, "MAST", 4) == 0 && sz > 0) {
				masters.emplace_back(reinterpret_cast<const char*>(d.data() + q + 6), sz - 1);
			}
			q += 6 + sz;
		}
		// every FLST's LNAM entries
		std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> lists;
		std::vector<std::pair<std::size_t, std::size_t>> stack{ { headerEnd, d.size() } };
		while (!stack.empty()) {
			auto [p, end] = stack.back();
			stack.pop_back();
			while (p + 24 <= end) {
				const auto size = u32(p + 4);
				if (std::memcmp(d.data() + p, "GRUP", 4) == 0) {
					if (size < 24 || p + size > end) break;
					stack.emplace_back(p + 24, p + size);
					p += size;
					continue;
				}
				if (p + 24 + size > end) break;
				if (std::memcmp(d.data() + p, "FLST", 4) == 0 && !(u32(p + 8) & 0x40000)) {
					auto& l = lists[u32(p + 12)];
					for (std::size_t q = p + 24; q + 6 <= p + 24 + size;) {
						const auto sz = u16(q + 4);
						if (std::memcmp(d.data() + q, "LNAM", 4) == 0 && sz == 4) {
							l.push_back(u32(q + 6));
						}
						q += 6 + sz;
					}
				}
				p += 24 + size;
			}
		}
		auto toRuntime = [&](std::uint32_t a_local) -> RE::TESFormID {
			const auto idx = a_local >> 24;
			const std::string_view name = idx < masters.size() ? std::string_view(masters[idx]) : kPlugin;
			auto file = dh->LookupModByName(name);
			if (!file || file->compileIndex == 0xFF) {
				return 0;
			}
			return file->IsLight() ? (0xFE000000u | (static_cast<std::uint32_t>(file->GetSmallFileCompileIndex()) << 12) | (a_local & 0xFFF)) :
			                         ((static_cast<std::uint32_t>(file->GetCompileIndex()) << 24) | (a_local & 0xFFFFFF));
		};
		const auto master = lists.find(static_cast<std::uint32_t>(masters.size() << 24) | kFrameRuleList);
		if (master == lists.end()) {
			REX::WARN("frame rules: FormList_PowerArmor_Frame_Paint_FrameRules not found in {}", path);
			return 0;
		}
		std::uint32_t n = 0, bad = 0;
		for (auto ruleID : master->second) {
			auto rule = lists.find(ruleID);
			if (rule == lists.end() || rule->second.size() != 2) {
				++bad;
				continue;
			}
			const auto frame = toRuntime(rule->second[0]);
			auto mod = RE::TESForm::GetFormByID<Mod>(toRuntime(rule->second[1]));
			if (!frame || !mod) {
				++bad;
				continue;
			}
			if (!g.frameRules.contains(frame)) {
				++n;
			}
			g.frameRules[frame] = mod;
		}
		REX::INFO("frame rules read from {}: {} entries, {} added beyond the game's list{}", path, master->second.size(), n,
			bad ? std::format(", {} unusable", bad) : std::string());
		return n;
	}

	// ------------------------------------------------------------------ data
	bool LoadData()
	{
		auto settings = Lookup<RE::BGSListForm>(kSettingsList);
		if (!settings) {
			REX::WARN("{} not loaded (or FormList_PowerArmor_Frame_Paint_Settings missing): plugin idle", kPlugin);
			return false;
		}
		auto s = Forms(settings);
		g.piece = s.size() > 0 && s[0] ? s[0]->As<RE::TESObjectARMO>() : nullptr;
		g.raiders = s.size() > 1 && s[1] ? s[1]->As<RE::TESFaction>() : nullptr;
		g.legacyPainted = Lookup<RE::TESFaction>(kLegacyPaintedFaction);
		g.kwPAFurniture = RE::TESForm::GetFormByID<RE::BGSKeyword>(kKeywordPAFurniture);
		if (!g.piece || !g.kwPAFurniture) {
			REX::ERROR("frame piece or FurnitureTypePowerArmor keyword missing: plugin idle");
			return false;
		}
		// Dynamically discover every paint OMOD targeting Keyword_AttachPoint_PowerArmor_Frame_Paint (0x237D)
		// so new paints added later in the CK or patch mods are recognized automatically.
		g.standard = Lookup<Mod>(kStandardPaintMod);
		auto kwAttach = Lookup<RE::BGSKeyword>(kKeywordAttachPaint);
		auto dh = RE::TESDataHandler::GetSingleton();
		if (kwAttach && dh) {
			const auto attachIdx = RE::detail::BGSKeywordGetIndexForTypedKeyword(kwAttach, RE::KeywordType::kAttachPoint);
			for (auto* mod : dh->GetFormArray<Mod>()) {
				if (mod && mod != g.standard && mod->attachPoint.keywordIndex == attachIdx) {
					g.paints.push_back(mod);
				}
			}
		}
		if (g.paints.empty()) {
			for (auto id : kPaintMods) {
				if (auto mod = Lookup<Mod>(id)) {
					if (id == kPaintMods[0]) {
						g.standard = mod;
					} else {
						g.paints.push_back(mod);
					}
				}
			}
		}
		auto pairs = [](RE::TESFormID a_master, auto&& a_add) {
			std::uint32_t n = 0;
			for (auto rule : Forms(Lookup<RE::BGSListForm>(a_master))) {
				auto items = Forms(rule ? rule->As<RE::BGSListForm>() : nullptr);
				auto mod = items.size() == 2 && items[1] ? items[1]->As<Mod>() : nullptr;
				if (!mod || !items[0]) {
					if (a_master != kFrameRuleList) REX::WARN("rule {:08X} ignored: needs exactly (target, paint OMOD)", rule ? rule->GetFormID() : 0);
					continue;
				}
				if (a_add(items[0], mod)) {
					++n;
				}
			}
			return n;
		};
		auto nf = pairs(kFactionRuleList, [](RE::TESForm* a_t, Mod* a_m) {
			auto f = a_t->As<RE::TESFaction>();
			if (f) g.factionRules.emplace_back(f, a_m);
			return f != nullptr;
		});
		auto nl = pairs(kLocationRuleList, [](RE::TESForm* a_t, Mod* a_m) {
			auto l = a_t->As<RE::BGSLocation>();
			if (l) g.locationRules.emplace_back(l, a_m);
			return l != nullptr;
		});
		auto nr = pairs(kFrameRuleList, [](RE::TESForm* a_t, Mod* a_m) {
			auto r = a_t->As<RE::TESObjectREFR>();
			if (r) g.frameRules[r->GetFormID()] = a_m;
			return r != nullptr;
		});
		// Build a runtime reset BGSMaterialSwap mapping EVERY paint's replacement BGSM back to base PowerArmorFrame.bgsm
		// (plus identity base -> base), so switching between any two paints or back to Standard ALWAYS matches & swaps cleanly!
		auto factories = RE::IFormFactory::GetFormFactories();
		if (auto* factory = factories[std::to_underlying(RE::ENUM_FORM_ID::kMSWP)]) {
			if (auto* form = factory->DoCreate()) {
				if (auto* swap = form->As<RE::BGSMaterialSwap>()) {
					const RE::BSFixedString baseMat{ "actors\\PowerArmor\\Frame\\PowerArmorFrame.bgsm" };
					const RE::BSFixedString sentMat{ "__reset_pa_frame.bgsm" };
					const RE::BSFixedString baseHands{ "actors\\PowerArmor\\Frame\\PowerArmor_Frame_Hands.bgsm" };
					swap->swapMap.emplace(baseMat, RE::BGSMaterialSwap::Entry{ baseMat, -1.0f });
					swap->swapMap.emplace(sentMat, RE::BGSMaterialSwap::Entry{ baseMat, -1.0f });
					swap->swapMap.emplace(baseHands, RE::BGSMaterialSwap::Entry{ baseHands, -1.0f });
					for (auto* mod : g.paints) {
						if (auto* ms = SwapOfMod(mod)) {
							for (auto& [orig, entry] : ms->swapMap) {
								if (!entry.swapMaterial.empty() && !orig.empty()) {
									swap->swapMap.emplace(entry.swapMaterial, RE::BGSMaterialSwap::Entry{ orig, -1.0f });
								}
							}
						}
					}
					g.standardSwap = swap;
					REX::INFO("built frame reset MSWP ({} material entries)", swap->swapMap.size());
				}
			}
		}
		REX::INFO("piece {:08X}; rules: {} faction, {} location, {} frame (game list); {} paints", g.piece->GetFormID(), nf, nl, nr, g.paints.size() + 1);
		LoadFrameRulesFromFile();
		REX::INFO("frame rules in use: {}", g.frameRules.size());
		return true;
	}

	// ------------------------------------------------------------------ co-save
	void SaveSet(const F4SE::SerializationInterface* a_intfc, std::uint32_t a_type, const std::unordered_set<RE::TESFormID>& a_set)
	{
		std::vector<RE::TESFormID> ids(a_set.begin(), a_set.end());
		const auto n = static_cast<std::uint32_t>(ids.size());
		if (a_intfc->OpenRecord(a_type, kSaveVersion)) {
			a_intfc->WriteRecordData(n);
			if (n) {
				a_intfc->WriteRecordData(ids.data(), n * sizeof(RE::TESFormID));
			}
		}
	}

	void OnSave(const F4SE::SerializationInterface* a_intfc)
	{
		std::scoped_lock l{ g_stateLock };
		SaveSet(a_intfc, kSaveFrames, g_doneFrames);
		SaveSet(a_intfc, kSaveActors, g_doneActors);
	}

	void OnLoad(const F4SE::SerializationInterface* a_intfc)
	{
		std::scoped_lock l{ g_stateLock };
		g_doneFrames.clear();
		g_doneActors.clear();
		std::uint32_t type, version, length;
		while (a_intfc->GetNextRecordInfo(type, version, length)) {
			if ((type != kSaveFrames && type != kSaveActors) || version != kSaveVersion) {
				continue;
			}
			auto& set = type == kSaveFrames ? g_doneFrames : g_doneActors;
			std::uint32_t n = 0;
			a_intfc->ReadRecordData(n);
			for (std::uint32_t i = 0; i < n; ++i) {
				RE::TESFormID id = 0;
				if (!a_intfc->ReadRecordData(id)) {
					break;
				}
				if (auto resolved = a_intfc->ResolveFormID(id)) {
					set.insert(*resolved);
				}
			}
		}
		REX::INFO("co-save: {} frames, {} actors already painted", g_doneFrames.size(), g_doneActors.size());
	}

	void OnRevert(const F4SE::SerializationInterface*)
	{
		std::scoped_lock l{ g_stateLock };
		g_doneFrames.clear();
		g_doneActors.clear();
	}

	// ------------------------------------------------------------------ F4SE
	void OnMessage(F4SE::MessagingInterface::Message* a_msg)
	{
		switch (a_msg->type) {
		case F4SE::MessagingInterface::kGameDataReady:
			if (!a_msg->data || g_ready) {
				break;
			}
			if (LoadData()) {
				SetPiecePlayable(false, "data loaded");
				WrapMenus();
				auto sinks = Sinks::Get();
				RE::TESCellAttachDetachEvent::GetEventSource()->RegisterSink(sinks);
				RE::TESObjectLoadedEvent::GetEventSource()->RegisterSink(sinks);
				RE::TESFurnitureEvent::GetEventSource()->RegisterSink(sinks);
				RE::TESContainerChangedEvent::GetEventSource()->RegisterSink(sinks);
				RE::UI::GetSingleton()->RegisterSink<RE::MenuOpenCloseEvent>(sinks);
				if (auto tasks = F4SE::GetTaskInterface()) {
					tasks->AddTaskPermanent([]() {
						if (g_ready) TickAfterLoad();
					});
				}
				g_ready = true;
				REX::INFO("ready");
			}
			break;
		case F4SE::MessagingInterface::kPreLoadGame:
			++g_loadGen;  // cancel delayed passes of the previous game
			break;
		case F4SE::MessagingInterface::kPostLoadGame:
		case F4SE::MessagingInterface::kNewGame:
			SetPiecePlayable(false, "game loaded");
			if (g_ready) {
				WrapMenus();  // no-op when already wrapped
				AfterLoad();
			}
			break;
		default:
			break;
		}
	}
}

F4SE_PLUGIN_VERSION = []() noexcept {
	F4SE::PluginVersionData data{};
	data.PluginName("PowerArmorFrameModding");
	data.PluginVersion({ 2, 1, 0, 0 });
	data.AuthorName("Project Aegis");
	data.UsesAddressLibrary(true);
	data.IsLayoutDependent(true);
	return data;
}();

F4SE_PLUGIN_LOAD(const F4SE::LoadInterface* a_f4se)
{
	F4SE::Init(a_f4se, { .logName = "PowerArmorFrameModding", .trampoline = true, .trampolineSize = 64 });
	if (a_f4se->IsEditor()) {
		return false;
	}
	InstallSyncFurnitureHook();
	auto messaging = F4SE::GetMessagingInterface();
	if (!messaging || !messaging->RegisterListener(OnMessage)) {
		REX::ERROR("could not register for F4SE messages");
		return false;
	}
	if (auto ser = F4SE::GetSerializationInterface()) {
		ser->SetUniqueID(kSaveUID);
		ser->SetSaveCallback(OnSave);
		ser->SetLoadCallback(OnLoad);
		ser->SetRevertCallback(OnRevert);
	}
	REX::INFO("loaded; waiting for game data");
	return true;
}
