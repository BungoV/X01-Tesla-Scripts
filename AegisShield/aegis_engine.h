// Shared engine layer for the Project Aegis F4SE plugins (Fallout4.exe 1.11.240, CommonLibF4).
// Everything here is an engine call: CommonLibF4's own functions, or an ID taken from the matching Papyrus native's
// body (noted at each). No Papyrus runs.
#pragma once

#include "F4SE/F4SE.h"
#include "RE/Fallout.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <cmath>
#include <random>
#include <string>
#include <vector>

namespace aegis
{
	// ------------------------------------------------------------------ random
	inline std::mt19937& Rng()
	{
		static std::mt19937 rng{ std::random_device{}() };
		return rng;
	}
	inline float RandF(float a_lo, float a_hi) { return std::uniform_real_distribution<float>(a_lo, a_hi)(Rng()); }
	inline int   RandI(int a_lo, int a_hi) { return std::uniform_int_distribution<int>(a_lo, a_hi)(Rng()); }

	// ------------------------------------------------------------------ spells
	// engine Actor::AddSpell (called by the Actor.AddSpell native)
	inline bool AddSpell(RE::Actor* a_actor, RE::SpellItem* a_spell)
	{
		using func_t = bool (*)(RE::Actor*, RE::SpellItem*);
		static REL::Relocation<func_t> func{ REL::ID(2231252) };
		return a_actor && a_spell && func(a_actor, a_spell);
	}

	// Actor.RemoveSpell native: queues the engine's remove-spell task (task 0x55); vm/stack unused
	inline void RemoveSpell(RE::Actor* a_actor, RE::SpellItem* a_spell)
	{
		using func_t = bool (*)(void*, std::uint32_t, RE::Actor*, RE::SpellItem*);
		static REL::Relocation<func_t> func{ REL::ID(2251566) };
		if (a_actor && a_spell) {
			func(nullptr, 0, a_actor, a_spell);
		}
	}

	inline bool HasSpell(RE::Actor* a_actor, RE::SpellItem* a_spell)
	{
		if (!a_actor || !a_spell) return false;
		for (auto s : a_actor->addedSpells) {
			if (s == a_spell) return true;
		}
		return false;
	}

	// engine instant cast (what Spell.Cast / RemoteCast do): a_source casts at a_target, blamed on a_blame
	// MagicCaster vtable slot 2 = CastSpellImmediate (verified 1.10.155 / 1.11.221 / 1.11.240)
	inline void CastSpell(RE::SpellItem* a_spell, RE::TESObjectREFR* a_source, RE::TESObjectREFR* a_target, RE::Actor* a_blame = nullptr)
	{
		if (!a_spell || !a_source) return;
		if (auto* caster = a_source->GetMagicCaster(static_cast<RE::MagicSystem::CastingSource>(3))) {  // instant
			using cast_t = void (*)(RE::MagicCaster*, RE::MagicItem*, bool, RE::TESObjectREFR*, float, bool, float, RE::Actor*);
			auto* vtbl = *reinterpret_cast<void***>(caster);
			reinterpret_cast<cast_t>(vtbl[2])(caster, a_spell, false, a_target, 1.0f, false, 0.0f, a_blame);
		}
	}

	// ------------------------------------------------------------------ actor values
	// ObjectReference.DamageValue native (body: AV flag check, -|amount| into the damage modifier; kills at 0 health)
	inline void DamageValue(RE::TESObjectREFR* a_ref, RE::ActorValueInfo* a_av, float a_amount)
	{
		using func_t = void (*)(RE::BSScript::IVirtualMachine*, std::uint32_t, RE::TESObjectREFR*, RE::ActorValueInfo*, float);
		static REL::Relocation<func_t> func{ REL::ID(2253402) };
		auto g = RE::GameVM::GetSingleton();
		auto vm = g ? g->GetVM().get() : nullptr;
		if (a_ref && a_av && vm && a_amount > 0.0f) {
			func(vm, 0, a_ref, a_av, a_amount);
		}
	}

	inline float GetAV(RE::Actor* a_actor, RE::ActorValueInfo* a_av) { return a_actor && a_av ? a_actor->GetActorValue(*a_av) : 0.0f; }
	inline float GetBaseAV(RE::Actor* a_actor, RE::ActorValueInfo* a_av) { return a_actor && a_av ? a_actor->GetBaseActorValue(*a_av) : 0.0f; }
	inline void  SetAV(RE::Actor* a_actor, RE::ActorValueInfo* a_av, float a_value)  // Papyrus SetValue sets the base value
	{
		if (a_actor && a_av) a_actor->SetBaseActorValue(*a_av, a_value);
	}

	inline RE::ActorValueInfo* HealthAV()
	{
		auto avs = RE::ActorValue::GetSingleton();
		return avs ? avs->health : nullptr;
	}

	// ------------------------------------------------------------------ references
	// engine reference creation (what PlaceAtMe does), at a reference's position and facing
	inline RE::TESObjectREFR* PlaceAtMe(RE::TESObjectREFR* a_ref, RE::TESForm* a_form, const RE::NiPoint3& a_offset = {})
	{
		auto dh = RE::TESDataHandler::GetSingleton();
		auto object = a_form ? a_form->As<RE::TESBoundObject>() : nullptr;
		auto cell = a_ref ? a_ref->GetParentCell() : nullptr;
		if (!dh || !object || !cell) return nullptr;
		RE::NEW_REFR_DATA data;
		const auto p = a_ref->GetPosition();
		data.location = RE::NiPoint3(p.x + a_offset.x, p.y + a_offset.y, p.z + a_offset.z);
		data.direction = RE::NiPoint3(a_ref->data.angle.x, a_ref->data.angle.y, a_ref->data.angle.z);
		data.object = object;
		data.interior = cell->IsInterior() ? cell : nullptr;
		data.world = cell->IsInterior() ? nullptr : cell->worldSpace;
		auto handle = dh->CreateReferenceAtLocation(data);
		auto ref = handle.get();
		return ref.get();
	}

	inline RE::TESObjectREFR* PlaceAtPos(RE::TESObjectREFR* a_ref, RE::TESForm* a_form, const RE::NiPoint3& a_pos)
	{
		auto dh = RE::TESDataHandler::GetSingleton();
		auto object = a_form ? a_form->As<RE::TESBoundObject>() : nullptr;
		auto cell = a_ref ? a_ref->GetParentCell() : nullptr;
		if (!dh || !object || !cell) return nullptr;
		RE::NEW_REFR_DATA data;
		data.location = a_pos;
		data.direction = RE::NiPoint3(0.0f, 0.0f, RandF(0.0f, 6.2831853f));
		data.object = object;
		data.interior = cell->IsInterior() ? cell : nullptr;
		data.world = cell->IsInterior() ? nullptr : cell->worldSpace;
		auto handle = dh->CreateReferenceAtLocation(data);
		auto ref = handle.get();
		return ref.get();
	}

	// Visual-only projectile launch (Projectile::Launch, ID 2236958 verified 1.11.240): no spell, no weapon, no ammo.
	inline std::uint32_t LaunchVisualProjectile(RE::BGSProjectile* a_projectile, RE::TESObjectREFR* a_shooter,
		RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_origin, float a_pitch, float a_yaw)
	{
		if (!a_projectile || !a_shooter || !a_cell) return 0;
		RE::ProjectileLaunchData data{
			.origin = a_origin,
			.contactNormal = RE::NiPoint3{ 0.0f, 0.0f, 0.0f },
			.projectileBase = a_projectile,
			.shooter = a_shooter,
			.shooterCombatController = nullptr,
			.fromWeapon = RE::BGSObjectInstanceT<RE::TESObjectWEAP>{ nullptr, nullptr },
			.fromAmmo = nullptr,
			.equipIndex = RE::BGSEquipIndex{ 0xFFFFFFFFu },
			.zAngle = a_yaw,
			.xAngle = a_pitch,
			.yAngle = 0.0f,
			.homingTarget = nullptr,
			.parentCell = a_cell,
			.spell = nullptr,
			.castingSource = static_cast<RE::MagicSystem::CastingSource>(4),
			.poison = nullptr,
			.area = 0,
			.power = 1.0f,
			.scale = 1.0f,
			.coneOfFireRadiusMult = 1.0f,
			.targetLimb = RE::BGSBodyPartDefs::LIMB_ENUM::kNone,
			.alwaysHit = false,
			.noDamageOutsideCombat = false,
			.autoAim = false,
			.useOrigin = true,
			.deferInitialization = false,
			.tracer = true,
			.forceConeOfFire = false,
			.intentionalMiss = false,
			.allow3D = true,
			.penetrates = false,
			.ignoreNearCollisions = true,
		};
		using func_t = RE::ProjectileHandle* (*)(RE::ProjectileHandle*, RE::ProjectileLaunchData*);
		static REL::Relocation<func_t> func{ REL::ID(2236958) };
		RE::ProjectileHandle handle;
		func(&handle, &data);
		return handle.get_handle();
	}

	// ObjectReference.ApplyHavokImpulse native (verified: x in xmm3, y/z/magnitude on the stack)
	inline void ApplyHavokImpulse(RE::TESObjectREFR* a_ref, float a_x, float a_y, float a_z, float a_mag)
	{
		using func_t = void (*)(RE::BSScript::IVirtualMachine*, std::uint32_t, RE::TESObjectREFR*, float, float, float, float);
		static REL::Relocation<func_t> func{ REL::ID(2253379) };
		auto g = RE::GameVM::GetSingleton();
		auto vm = g ? g->GetVM().get() : nullptr;
		if (a_ref && vm) func(vm, 0, a_ref, a_x, a_y, a_z, a_mag);
	}

	inline bool HasKeywordInList(RE::TESObjectREFR* a_ref, RE::BGSListForm* a_list)
	{
		if (!a_ref || !a_list) return false;
		for (auto form : a_list->arrayOfForms) {
			auto kw = form ? form->As<RE::BGSKeyword>() : nullptr;
			if (kw && a_ref->HasKeywordHelper(kw, nullptr)) return true;
		}
		return false;
	}

	inline void Notify(const char* a_text) { RE::SendHUDMessage::ShowHUDMessage(a_text, nullptr, false, false); }

	inline float Dist(RE::TESObjectREFR* a, RE::TESObjectREFR* b) { return a->GetPosition().GetDistance(b->GetPosition()); }

	// --- locks / activation, as the ObjectReference natives do it (bodies of SetLockLevel 2253546, Lock 2253489,
	//     BlockActivation 2253391)
	namespace detail
	{
		inline RE::REFR_LOCK* CreateLock(RE::TESObjectREFR* a_ref)
		{
			using func_t = RE::REFR_LOCK* (*)(RE::TESObjectREFR*);
			static REL::Relocation<func_t> func{ REL::ID(2202646) };
			return func(a_ref);
		}
		inline void LockChanged(RE::TESObjectREFR* a_ref)
		{
			a_ref->AddLockChange();
			using vfunc_t = void (*)(RE::TESObjectREFR*, bool);
			(*reinterpret_cast<vfunc_t**>(a_ref))[0x148 / 8](a_ref, true);
		}
		inline void SetExtraFlag(RE::TESObjectREFR* a_ref, std::uint32_t a_flag, bool a_set)
		{
			using func_t = void (*)(RE::ExtraDataList*, std::uint32_t, bool);
			static REL::Relocation<func_t> func{ REL::ID(2190560) };
			if (a_ref->extraList) func(a_ref->extraList.get(), a_flag, a_set);
		}
	}

	inline void SetLockLevel(RE::TESObjectREFR* a_ref, std::uint8_t a_level)
	{
		if (!a_ref) return;
		auto lock = a_ref->GetLock();
		const bool created = lock == nullptr;
		if (!lock) lock = detail::CreateLock(a_ref);
		if (!lock) return;
		lock->baseLevel = a_level;
		if (created) lock->SetLocked(false);
		detail::LockChanged(a_ref);
	}

	inline void Lock(RE::TESObjectREFR* a_ref, bool a_lock)
	{
		if (!a_ref) return;
		auto lock = a_ref->GetLock();
		if (!lock && a_lock) lock = detail::CreateLock(a_ref);
		if (!lock) return;
		lock->SetLocked(a_lock);
		detail::LockChanged(a_ref);
	}

	inline void BlockActivation(RE::TESObjectREFR* a_ref, bool a_block, bool a_hideText)
	{
		if (!a_ref) return;
		a_ref->AddChange(0x80000000);
		detail::SetExtraFlag(a_ref, 1, a_block);
		detail::SetExtraFlag(a_ref, 8, a_hideText);
	}

	// ------------------------------------------------------------------ sound: native handles (what Sound.Play does)
	// A handle lives only as long as this session's sound system; nothing about it is saved, so a load can't leave a
	// stale instance behind. Loops are re-created from state after a load (see the plugins' kPostLoadGame).
	class Sound
	{
	public:
		// one-shot or loop start at a reference (follows its 3D when it has one)
		bool Play(RE::BGSSoundDescriptorForm* a_desc, RE::TESObjectREFR* a_at)
		{
			Stop();
			auto mgr = RE::BSAudioManager::GetSingleton();
			if (!mgr || !a_desc || !a_at) return false;
			const auto pos = a_at->GetPosition();
			using dist_t = float (*)(RE::BSAudioManager*, const RE::NiPoint3*);  // distance to the listener (Sound.Play)
			static REL::Relocation<dist_t> listenerDistance{ REL::ID(2267159) };
			const float distance = listenerDistance(mgr, &pos);
			if (!mgr->GetSoundHandle(handle, static_cast<const RE::BSISoundDescriptor*>(a_desc), distance, 0x10, nullptr)) {
				handle = {};
				return false;
			}
			followed = a_at->Get3D();
			if (followed) handle.SetObjectToFollow(followed);
			else handle.SetPosition(pos);
			if (!handle.Play()) {
				handle = {};
				return false;
			}
			return true;
		}

		void Stop()
		{
			if (Active()) handle.Stop();
			handle = {};
			followed = nullptr;
		}

		// the actor's 3D was rebuilt (power armour in/out, race/model change): keep the loop on it
		void Refollow(RE::TESObjectREFR* a_at)
		{
			if (!Active() || !a_at) return;
			auto node = a_at->Get3D();
			if (node && node != followed) {
				handle.SetObjectToFollow(node);
				followed = node;
			}
		}

		void SetVolume(float a_volume)  // Sound.SetInstanceVolume's engine call
		{
			using func_t = void (*)(RE::BSSoundHandle*, float);
			static REL::Relocation<func_t> func{ REL::ID(2267057) };
			if (Active()) func(&handle, std::clamp(a_volume, 0.0f, 1.0f));
		}

		[[nodiscard]] bool Active() const { return handle.soundID != static_cast<std::uint32_t>(-1); }
		[[nodiscard]] bool Playing() const { return Active() && handle.IsPlaying(); }
		void Forget() { handle = {}; followed = nullptr; }  // after a load: the old id means nothing any more

		RE::BSSoundHandle handle;
		RE::NiAVObject*   followed{ nullptr };
	};

	inline void PlayOnce(RE::BGSSoundDescriptorForm* a_desc, RE::TESObjectREFR* a_at, float a_volume = 1.0f)
	{
		Sound s;
		if (s.Play(a_desc, a_at) && a_volume != 1.0f) {
			s.SetVolume(a_volume);
		}
		s.Forget();  // let it finish on its own
	}

	// ------------------------------------------------------------------ the hit hook (shared call site, chain-safe)
	// Actor::DoHitMe has one caller (the hit task in ID 2229323); several Aegis plugins can hook it: each hook keeps
	// whatever the call pointed at before it (the game, or the plugin hooked earlier) and calls that.
	using DoHitMe_t = void (*)(RE::Actor*, RE::HitData*);
	inline DoHitMe_t InstallDoHitMeHook(DoHitMe_t a_hook)
	{
		REL::Relocation<std::uintptr_t> site{ REL::ID(2229323), 0x8F7 };
		const auto addr = site.address();
		if (*reinterpret_cast<const std::uint8_t*>(addr) != 0xE8) {
			REX::ERROR("DoHitMe call site not found (game version?): hit hook NOT installed");
			return nullptr;
		}
		const auto target = addr + 5 + *reinterpret_cast<const std::int32_t*>(addr + 1);
		const auto game = REL::Relocation<std::uintptr_t>{ REL::ID(2231148) }.address();
		auto& tramp = REL::GetTrampoline();
		auto original = reinterpret_cast<DoHitMe_t>(tramp.write_call<5>(addr, a_hook));
		REX::INFO("DoHitMe hook installed{}", target == game ? "" : " (chained after another plugin's hook)");
		return original;
	}

	// ------------------------------------------------------------------ plugin files on disk
	// A plugin file as the game sees it (MO2's VFS included): records by form ID, for data the game drops at load
	// (non-persistent refs in FormLists, trigger boxes) or that a plugin wants to read itself.
	class PluginFile
	{
	public:
		struct Record
		{
			char type[5]{};
			std::uint32_t formID{};
			std::uint32_t flags{};
			std::vector<std::pair<std::string, std::vector<std::uint8_t>>> subs;
			const std::vector<std::uint8_t>* Sub(const char* a_type) const
			{
				for (auto& [t, d] : subs) {
					if (t == a_type) return &d;
				}
				return nullptr;
			}
		};

		bool Load(const std::string& a_name)
		{
			name = a_name;
			std::FILE* fp = nullptr;
			if (fopen_s(&fp, ("Data\\" + a_name).c_str(), "rb") != 0 || !fp) return false;
			std::fseek(fp, 0, SEEK_END);
			const long size = std::ftell(fp);
			std::fseek(fp, 0, SEEK_SET);
			data.resize(static_cast<std::size_t>(std::max(0L, size)));
			const bool ok = std::fread(data.data(), 1, data.size(), fp) == data.size();
			std::fclose(fp);
			if (!ok || data.size() < 24 || std::memcmp(data.data(), "TES4", 4) != 0) return false;
			const std::size_t headerEnd = 24 + U32(4);
			for (std::size_t q = 24; q + 6 <= headerEnd && headerEnd <= data.size();) {
				const auto sz = U16(q + 4);
				if (std::memcmp(data.data() + q, "MAST", 4) == 0 && sz > 0) masters.emplace_back(reinterpret_cast<const char*>(data.data() + q + 6), sz - 1);
				q += 6 + sz;
			}
			std::vector<std::pair<std::size_t, std::size_t>> stack{ { headerEnd, data.size() } };
			while (!stack.empty()) {
				auto [p, end] = stack.back();
				stack.pop_back();
				while (p + 24 <= end) {
					const auto size32 = U32(p + 4);
					if (std::memcmp(data.data() + p, "GRUP", 4) == 0) {
						if (size32 < 24 || p + size32 > end) break;
						stack.emplace_back(p + 24, p + size32);
						p += size32;
						continue;
					}
					if (p + 24 + size32 > end) break;
					offsets[U32(p + 12)] = p;
					p += 24 + size32;
				}
			}
			return true;
		}

		// the record (uncompressed records only: refs, lists, effects are stored plain)
		bool Get(std::uint32_t a_fileFormID, Record& a_out) const
		{
			auto it = offsets.find(a_fileFormID);
			if (it == offsets.end()) return false;
			const auto p = it->second;
			std::memcpy(a_out.type, data.data() + p, 4);
			a_out.formID = a_fileFormID;
			a_out.flags = U32(p + 8);
			a_out.subs.clear();
			if (a_out.flags & 0x40000) return false;
			const auto size = U32(p + 4);
			for (std::size_t q = p + 24; q + 6 <= p + 24 + size;) {
				const auto sz = U16(q + 4);
				a_out.subs.emplace_back(std::string(reinterpret_cast<const char*>(data.data() + q), 4),
					std::vector<std::uint8_t>(data.begin() + q + 6, data.begin() + q + 6 + sz));
				q += 6 + sz;
			}
			return true;
		}

		// file-local ID (master index in the top byte) <-> the ID in the current load order
		RE::TESFormID ToRuntime(std::uint32_t a_local) const
		{
			auto dh = RE::TESDataHandler::GetSingleton();
			const auto idx = a_local >> 24;
			const std::string_view n = idx < masters.size() ? std::string_view(masters[idx]) : std::string_view(name);
			auto file = dh ? dh->LookupModByName(n) : nullptr;
			if (!file) return 0;
			return file->IsLight() ? (0xFE000000u | (static_cast<std::uint32_t>(file->GetSmallFileCompileIndex()) << 12) | (a_local & 0xFFF)) :
			                         ((static_cast<std::uint32_t>(file->GetCompileIndex()) << 24) | (a_local & 0xFFFFFF));
		}
		std::uint32_t ToFile(std::uint32_t a_ownLocal) const { return static_cast<std::uint32_t>(masters.size() << 24) | (a_ownLocal & 0xFFFFFF); }

		std::string name;
		std::vector<std::string> masters;

	private:
		std::uint32_t U32(std::size_t o) const { std::uint32_t v; std::memcpy(&v, data.data() + o, 4); return v; }
		std::uint16_t U16(std::size_t o) const { std::uint16_t v; std::memcpy(&v, data.data() + o, 2); return v; }
		std::vector<std::uint8_t> data;
		std::unordered_map<std::uint32_t, std::size_t> offsets;
	};

	// ------------------------------------------------------------------ simple ini
	class Ini
	{
	public:
		bool Load(const char* a_path)
		{
			std::FILE* fp = nullptr;
			if (fopen_s(&fp, a_path, "rb") != 0 || !fp) return false;
			char buf[1024];
			std::string section;
			while (std::fgets(buf, sizeof(buf), fp)) {
				std::string line(buf);
				bool quoted = false;
				for (std::size_t i = 0; i < line.size(); ++i) {  // comments start at ; or # outside quotes
					if (line[i] == '"') quoted = !quoted;
					else if (!quoted && (line[i] == ';' || line[i] == '#')) {
						line.resize(i);
						break;
					}
				}
				Trim(line);
				if (line.empty()) continue;
				if (line.front() == '[' && line.back() == ']') {
					section = line.substr(1, line.size() - 2);
					continue;
				}
				auto eq = line.find('=');
				if (eq == std::string::npos) continue;
				std::string k = line.substr(0, eq), v = line.substr(eq + 1);
				Trim(k);
				Trim(v);
				if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
				values.emplace_back(section, k, v);
			}
			std::fclose(fp);
			return true;
		}
		const std::string* Find(const char* a_section, const char* a_key) const
		{
			for (auto& [s, k, v] : values) {
				if (_stricmp(s.c_str(), a_section) == 0 && _stricmp(k.c_str(), a_key) == 0) return &v;
			}
			return nullptr;
		}
		void Get(const char* s, const char* k, float& a_out) const { if (auto v = Find(s, k)) try { a_out = std::stof(*v); } catch (...) {} }
		void Get(const char* s, const char* k, int& a_out) const { if (auto v = Find(s, k)) try { a_out = std::stoi(*v, nullptr, 0); } catch (...) {} }
		void Get(const char* s, const char* k, bool& a_out) const { if (auto v = Find(s, k)) try { a_out = std::stoi(*v) != 0; } catch (...) {} }
		void Get(const char* s, const char* k, std::uint32_t& a_out) const { if (auto v = Find(s, k)) try { a_out = static_cast<std::uint32_t>(std::stoul(*v, nullptr, 0)); } catch (...) {} }
		void Get(const char* s, const char* k, std::string& a_out) const { if (auto v = Find(s, k)) a_out = *v; }
		std::vector<std::tuple<std::string, std::string, std::string>> values;

	private:
		static void Trim(std::string& s)
		{
			s.erase(0, s.find_first_not_of(" \t\r\n"));
			s.erase(s.find_last_not_of(" \t\r\n") + 1);
		}
	};
}
