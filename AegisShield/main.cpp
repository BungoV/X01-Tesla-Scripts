// AegisArmor 1.3 - Project Aegis: the X-01 Aegis Tesla armour's scripted systems as one F4SE plugin (no Papyrus).
//
//   AEGISShieldScript               the Tesla shield: absorbs non-melee hits, 20-tier charge shader, hit flash/sound,
//                                   rapid-hit buffer, active + intensity loops, critical beep, break (explosion, break
//                                   flash, depleted loop/spell/debuff, fusion core drain), recharge delay, lead-in,
//                                   recharge, fully-charged buff, power/armour gating
//   AEGISMeleeRetaliationScript     melee goes through the shield and zaps the attacker: damage back, stagger,
//                                   paralysis build-up
//   AEGISLightningCloakScript       arcs lightning at enemies while the shield holds charge (+ chain arc), paralysis
//                                   build-up, friendly arcs heal back
//   AEGISImpactWaveScript           a hard power armour landing discharges the shield into a shock wave
//   AEGISDeathEffectScript /        whoever the Tesla lightning touched and then dies: disintegration (or the
//   AEGISElectrocutionRagdollScript electrocution ragdoll twitch)
//   AEGISLightningBoltEffectScript  shield wearers with charge are immune to the arcs
//   AEGISArtObjectVFXDelayScript    each piece's glow (and the torso fan), staggered in after its delay - played with
//                                   the engine's own VisualEffect.Play/Stop, once per running effect instance
//   (new) frame fan                 parked power armour frames showing an X01 fan torso (standard or Tesla) run the
//                                   torso fan effect (fan only, no Tesla lightning), seamless through entry/exit
//
// Same records (X01Remastered.esp), same activation (the Tesla torso's enchantments: all 6 Tesla pieces worn), same
// numbers (AegisArmor.ini holds the values the ESP gave the scripts). Sounds are native sound handles: nothing to
// desync on save/load, loops are rebuilt from state after a load.

#include "aegis_engine.h"

#include <atomic>
#include <chrono>
#include <format>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

using namespace aegis;

namespace
{
	constexpr const char* kPlugin = "X01Remastered.esp";

	// ------------------------------------------------------------------ settings (defaults = the ESP's script values)
	struct Settings
	{
		// AEGISShieldScript
		float healthFraction{ 0.0625f };
		float rechargeTime{ 2.75f };
		float fullBreakDelay{ 6.0f };
		float partialBreakDelay{ 6.0f };
		float criticalThreshold{ 25.0f };
		float breakSpellLinger{ 0.4f };
		float hitSpellLinger{ 0.2f };
		float rechargeStartSpellLinger{ 0.5f };
		float rechargeLeadIn{ 0.5f };
		float tickInterval{ 0.2f };
		float bufferTime{ 0.1f };
		float breakPowerDrain{ 25.0f };
		float hitPowerDrain{ 0.25f };
		float requiredPieces{ 6.0f };
		bool  meleeBypass{ true };
		float meleeCostMultiplier{ 1.0f };
		bool  rechargeHealthScaling{ false };
		float rechargeScalingDampening{ 0.5f };
		float rechargeReferenceHealth{ 85.0f };
		bool  playersOnly{ false };  // false: NPCs in a full Tesla set get the shield too (as the enchantment does)
		float fadeTopPercent{ 5.0f };    // smooth rim-alpha fade band near 100% (e.g. 95-100%)
		bool  criticalColorShift{ false };
		float criticalRimR{ 1.0f };      // optional rim color blended toward below criticalThreshold if bCriticalColorShift = 1
		float criticalRimG{ 0.30f };
		float criticalRimB{ 0.15f };
		bool  hitFlashScale{ true };     // scale hit flash brightness & linger by hit severity
		float hitFlashMinAlpha{ 0.35f };
		float hitFlashMaxLinger{ 0.45f };
		float rimHDRBoost{ 1.0f };       // HDR overbright multiplier (1.0 = exact ESP brightness; >1.0 = brighter)
		float rimHDRHighExpBoost{ 0.0f };// optional extra HDR boost as fEdgeExponent rises toward 8.0
		float rimFlickerAmp{ 0.0f };     // optional high-frequency electrical crackle amplitude on HDR intensity
		bool  dynamicUV{ true };         // replace constant one-way UV scroll with instant erratic arc-snap UV jumps (no scrolling)
		float uvJitterInterval{ 0.05f }; // seconds between instant random UV jumps
		// AEGISLightningCloakScript
		bool  cloak{ true };
		bool  constantLightning{ false }; // 0 = sparse erratic bolts (default), 1 = continuous re-aimed beam
		float beamRefresh{ 0.1f };        // seconds between visual beam draws when bConstantLightning = 1
		float cloakRadius{ 600.0f };
		float directArcRadius{ 250.0f };  // enemies <= this distance get a direct arc; farther enemies get a ground-bounce arc
		float groundArcMinDist{ 100.0f }; // random combat ground arc min radius around wearer
		float groundArcMaxDist{ 260.0f }; // random combat ground arc max radius around wearer
		float ambientArcIntervalMin{ 0.22f }; // per-channel min seconds between independent scattered ground arcs
		float ambientArcIntervalMax{ 0.70f }; // per-channel max seconds between independent scattered ground arcs
		int   ambientArcCountMax{ 3 };        // number of independent asynchronous ambient arc channels (1..3)
		float boltDuration{ 0.32f };          // on-screen lifetime of each lightning bolt (seconds, with smooth fade-out)
		float boltScale{ 1.0f };              // visual scale of lightning bolts (width is tuned natively in ShieldTesla_Beam.nif)
		float boltHealthPercent{ 0.01f };
		float groundBounceDamageMult{ 0.65f }; // damage & paralysis multiplier when arc bounces off the ground first
		float chainFalloffMult{ 0.50f };       // damage & paralysis multiplier per chain jump (e.g. 0.5 -> 50% -> 25%)
		int   maxChainJumps{ 2 };              // max enemy-to-enemy chain jumps per discharge
		float boltInterval{ 0.5f };       // min interval (seconds) between sparse bolts
		float boltIntervalMax{ 1.15f };   // max interval (seconds) for randomized erratic cadence
		float idleInterval{ 1.5f };
		float chainRadius{ 350.0f };
		bool  chain{ true };
		float cloakStep[4]{ 3.0f, 8.0f, 2.0f, 1.0f };  // standard, vulnerable, resistant, very resistant
		float cloakBonus[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
		// AEGISMeleeRetaliationScript
		float retPct[4]{ 75.0f, 100.0f, 50.0f, 25.0f };
		float retStep[4]{ 12.5f, 25.0f, 6.25f, 3.125f };
		float retBonus[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
		// AEGISImpactWaveScript
		bool  impactWave{ true };
		float impactMinShield{ 25.0f };
		float impactMinFallHeight{ 300.0f };  // the landing that counts as a power armour impact landing
		// AEGISDeathEffectScript / AEGISElectrocutionRagdollScript
		int   vaporizeChance{ 100 };
		int   ragdollChance{ 0 };
		int   ragdollPulses{ 20 };
		float ragdollInterval{ 0.1f };
		float ragdollImpulse{ 60.0f };
		float ragdollVerticalBias{ 0.3f };
		// AEGISArtObjectVFXDelayScript
		bool  pieceGlow{ true };
		bool  frameFan{ true };   // parked frames: the torso fan (fan, glow, shimmer, light) without the Tesla extras
	} cfg;

	void LoadSettings()
	{
		Ini ini;
		if (!ini.Load("Data\\F4SE\\Plugins\\AegisShield.ini") && !ini.Load("Data\\F4SE\\Plugins\\AegisArmor.ini")) {
			REX::INFO("no AegisShield.ini: using defaults");
			return;
		}
		ini.Get("Shield", "fShieldHealthFraction", cfg.healthFraction);
		ini.Get("Shield", "fRechargeTime", cfg.rechargeTime);
		ini.Get("Shield", "fFullBreakRechargeDelay", cfg.fullBreakDelay);
		ini.Get("Shield", "fPartialBreakRechargeDelay", cfg.partialBreakDelay);
		ini.Get("Shield", "fCriticalThreshold", cfg.criticalThreshold);
		ini.Get("Shield", "fBreakSpellLinger", cfg.breakSpellLinger);
		ini.Get("Shield", "fHitSpellLinger", cfg.hitSpellLinger);
		ini.Get("Shield", "fRechargeStartSpellLinger", cfg.rechargeStartSpellLinger);
		ini.Get("Shield", "fRechargeStartLeadIn", cfg.rechargeLeadIn);
		ini.Get("Shield", "fTickInterval", cfg.tickInterval);
		ini.Get("Shield", "fRapidHitBufferTime", cfg.bufferTime);
		ini.Get("Shield", "fBreakPowerDrain", cfg.breakPowerDrain);
		ini.Get("Shield", "fHitPowerDrain", cfg.hitPowerDrain);
		ini.Get("Shield", "fRequiredArmorPieces", cfg.requiredPieces);
		ini.Get("Shield", "bMeleeBypass", cfg.meleeBypass);
		ini.Get("Shield", "fMeleeCostMultiplier", cfg.meleeCostMultiplier);
		ini.Get("Shield", "bRechargeHealthScaling", cfg.rechargeHealthScaling);
		ini.Get("Shield", "fRechargeScalingDampening", cfg.rechargeScalingDampening);
		ini.Get("Shield", "fRechargeReferenceHealth", cfg.rechargeReferenceHealth);
		ini.Get("Shield", "bPlayerOnly", cfg.playersOnly);
		ini.Get("Shield", "fFadeTopPercent", cfg.fadeTopPercent);
		ini.Get("Shield", "bCriticalColorShift", cfg.criticalColorShift);
		ini.Get("Shield", "fCriticalRimR", cfg.criticalRimR);
		ini.Get("Shield", "fCriticalRimG", cfg.criticalRimG);
		ini.Get("Shield", "fCriticalRimB", cfg.criticalRimB);
		ini.Get("Shield", "bHitFlashScale", cfg.hitFlashScale);
		ini.Get("Shield", "fHitFlashMinAlpha", cfg.hitFlashMinAlpha);
		ini.Get("Shield", "fHitFlashMaxLinger", cfg.hitFlashMaxLinger);
		ini.Get("Shield", "fRimHDRBoost", cfg.rimHDRBoost);
		ini.Get("Shield", "fRimHDRHighExpBoost", cfg.rimHDRHighExpBoost);
		ini.Get("Shield", "fRimFlickerAmp", cfg.rimFlickerAmp);
		ini.Get("Shield", "bDynamicUV", cfg.dynamicUV);
		ini.Get("Shield", "fUVJitterInterval", cfg.uvJitterInterval);
		ini.Get("Cloak", "bEnabled", cfg.cloak);
		ini.Get("Cloak", "bConstantLightning", cfg.constantLightning);
		ini.Get("Cloak", "fBeamRefresh", cfg.beamRefresh);
		ini.Get("Cloak", "fRadius", cfg.cloakRadius);
		ini.Get("Cloak", "fDirectArcRadius", cfg.directArcRadius);
		ini.Get("Cloak", "fGroundArcMinDist", cfg.groundArcMinDist);
		ini.Get("Cloak", "fGroundArcMaxDist", cfg.groundArcMaxDist);
		ini.Get("Cloak", "fAmbientArcIntervalMin", cfg.ambientArcIntervalMin);
		ini.Get("Cloak", "fAmbientArcIntervalMax", cfg.ambientArcIntervalMax);
		ini.Get("Cloak", "iAmbientArcCountMax", cfg.ambientArcCountMax);
		ini.Get("Cloak", "fBoltDuration", cfg.boltDuration);
		ini.Get("Cloak", "fBoltScale", cfg.boltScale);
		ini.Get("Cloak", "fBoltDamageHealthPercent", cfg.boltHealthPercent);
		ini.Get("Cloak", "fGroundBounceDamageMult", cfg.groundBounceDamageMult);
		ini.Get("Cloak", "fChainFalloffMult", cfg.chainFalloffMult);
		ini.Get("Cloak", "iMaxChainJumps", cfg.maxChainJumps);
		ini.Get("Cloak", "fBoltInterval", cfg.boltInterval);
		ini.Get("Cloak", "fBoltIntervalMax", cfg.boltIntervalMax);
		ini.Get("Cloak", "fIdleInterval", cfg.idleInterval);
		ini.Get("Cloak", "fChainRadius", cfg.chainRadius);
		ini.Get("Cloak", "bChain", cfg.chain);
		ini.Get("Cloak", "fStandardParalysisStep", cfg.cloakStep[0]);
		ini.Get("Cloak", "fVulnerableParalysisStep", cfg.cloakStep[1]);
		ini.Get("Cloak", "fResistantParalysisStep", cfg.cloakStep[2]);
		ini.Get("Cloak", "fVeryResistantParalysisStep", cfg.cloakStep[3]);
		ini.Get("Cloak", "fStandardParalysisBonus", cfg.cloakBonus[0]);
		ini.Get("Cloak", "fVulnerableParalysisBonus", cfg.cloakBonus[1]);
		ini.Get("Cloak", "fResistantParalysisBonus", cfg.cloakBonus[2]);
		ini.Get("Cloak", "fVeryResistantParalysisBonus", cfg.cloakBonus[3]);
		ini.Get("Retaliation", "fStandardDamagePercent", cfg.retPct[0]);
		ini.Get("Retaliation", "fVulnerableDamagePercent", cfg.retPct[1]);
		ini.Get("Retaliation", "fResistantDamagePercent", cfg.retPct[2]);
		ini.Get("Retaliation", "fVeryResistantDamagePercent", cfg.retPct[3]);
		ini.Get("Retaliation", "fStandardParalysisStep", cfg.retStep[0]);
		ini.Get("Retaliation", "fVulnerableParalysisStep", cfg.retStep[1]);
		ini.Get("Retaliation", "fResistantParalysisStep", cfg.retStep[2]);
		ini.Get("Retaliation", "fVeryResistantParalysisStep", cfg.retStep[3]);
		ini.Get("Retaliation", "fStandardParalysisBonus", cfg.retBonus[0]);
		ini.Get("Retaliation", "fVulnerableParalysisBonus", cfg.retBonus[1]);
		ini.Get("Retaliation", "fResistantParalysisBonus", cfg.retBonus[2]);
		ini.Get("Retaliation", "fVeryResistantParalysisBonus", cfg.retBonus[3]);
		ini.Get("ImpactWave", "bEnabled", cfg.impactWave);
		ini.Get("ImpactWave", "fMinShield", cfg.impactMinShield);
		ini.Get("ImpactWave", "fMinFallHeight", cfg.impactMinFallHeight);
		ini.Get("Death", "iVaporizeChance", cfg.vaporizeChance);
		ini.Get("Death", "iRagdollChance", cfg.ragdollChance);
		ini.Get("Death", "iRagdollPulses", cfg.ragdollPulses);
		ini.Get("Death", "fRagdollInterval", cfg.ragdollInterval);
		ini.Get("Death", "fRagdollImpulse", cfg.ragdollImpulse);
		ini.Get("Death", "fRagdollVerticalBias", cfg.ragdollVerticalBias);
		ini.Get("Glow", "bEnabled", cfg.pieceGlow);
		ini.Get("Glow", "bFrameFan", cfg.frameFan);
		cfg.tickInterval = std::max(0.05f, cfg.tickInterval);
		cfg.rechargeTime = std::max(0.1f, cfg.rechargeTime);
		cfg.beamRefresh = std::max(0.03f, cfg.beamRefresh);
		REX::INFO("settings: shield {:.4f}x health, recharge {:.2f}s after {:.1f}s, melee bypass {}, cloak {} ({:.0f} units, every {:.2f}s), impact wave {}",
			cfg.healthFraction, cfg.rechargeTime, cfg.partialBreakDelay, cfg.meleeBypass, cfg.cloak, cfg.cloakRadius, cfg.boltInterval, cfg.impactWave);
	}

	// ------------------------------------------------------------------ records
	struct Forms
	{
		RE::ActorValueInfo* charge{};          // ShieldTesla_Charge
		RE::ActorValueInfo* pieces{};          // PowerArmor_X01_Tesla (6 = full set)
		RE::ActorValueInfo* suppressExplosion{};
		RE::ActorValueInfo* retaliationDamage{};
		RE::ActorValueInfo* paralysisBuildup{};
		RE::ActorValueInfo* cloakActive{};
		RE::ActorValueInfo* powerSource{};     // fusion core charge
		RE::ActorValueInfo* energyResist{};
		RE::SpellItem* tiers[21]{};            // kept for cleaning up legacy saves
		RE::SpellItem* bandSpells[5]{};        // 1=75-100%(none), 2=50-75%(Low), 3=25-50%(Med), 4=0-25%(High)
		RE::TESEffectShader* bandShaders[5]{}; // matching EFSHs for the 4 spark-NIF bands
		struct ShaderKeyframe {
			float fillR{ 1.0f }, fillG{ 1.0f }, fillB{ 1.0f }, fillAlpha{ 0.0f };
			float edgeR{ 140.0f / 255.0f }, edgeG{ 236.0f / 255.0f }, edgeB{ 1.0f }, edgeAlpha{ 1.0f };
			float edgeExp{ 8.0f };
		};
		ShaderKeyframe keyframes[5]{};         // ESP-driven keyframes at 0%(T20), 25%(T16), 50%(T11), 75%(T6), 100%(T1)
		bool anyKeyframeFill{ false };
		RE::TESEffectShader* hitShader{};           // hit flash EFSH (0x22EB) scaled by hit severity + dynamic UV
		RE::TESEffectShader* breakShader{};         // break EFSH (0x22B0) dynamic UV
		RE::TESEffectShader* rechargeStartShader{}; // recharge start EFSH (0x230A) dynamic UV
		RE::TESEffectShader* depletedShader{};      // depleted EFSH (0x2310) dynamic UV
		RE::SpellItem* breakSpell{};
		RE::SpellItem* depleted{};
		RE::SpellItem* depletedDebuff{};
		RE::SpellItem* buff{};
		RE::SpellItem* hit{};
		RE::SpellItem* rechargeStart{};
		RE::SpellItem* paralysis{};
		RE::SpellItem* stagger{};
		RE::SpellItem* disintegration{};
		RE::SpellItem* arcSpell{};
		RE::BGSProjectile* arcProjectile{};        // tight enemy-targeting beam (0x2366 -> ShieldTesla_Beam.nif)
		RE::BGSProjectile* ambientArcProjectile{}; // wide-splay ambient AoE beam (0x2441 -> ShieldTesla_AmbientBeam.nif)
		RE::BGSExplosion*  groundSparkExpl{};  // Explosion_PowerArmor_X01_ShieldTesla_HitImpact (0x243F -> ShieldTesla_HitImpact.nif)
		RE::BGSExplosion*  shieldHitImpact{};  // Explosion_PowerArmor_X01_ShieldTesla_HitImpact (0x243F -> ShieldTesla_HitImpact.nif, includes merged HitSparks)
		RE::BGSExplosion*  fpRechargeSweep{};  // Explosion_PowerArmor_X01_ShieldTesla_FPSweep (0x2443 -> ShieldTesla_FPRechargeSweep.nif)
		RE::BGSExplosion* explosion{};
		RE::TESForm*   xmarker{};
		RE::BGSSoundDescriptorForm *sdBreak{}, *sdCritical{}, *sdDepleted{}, *sdHit{}, *sdIntensity{}, *sdRecharge{}, *sdRecharged{},
			*sdRechargeStart{}, *sdActive{}, *sdArc{};
		RE::BGSListForm *immune{}, *veryResistant{}, *resistant{}, *vulnerable{}, *paTreatAs{};
		RE::BGSKeyword *melee1H{}, *melee2H{}, *unarmed{};
		struct Glow { RE::EffectSetting* effect; RE::BGSReferenceEffect* vfx; float wait; };
		std::vector<Glow> glows;
		// parked frames: 0=Torso NoUpgrade fan, 1..6=Tesla Torso/LegL/LegR/ArmL/ArmR/Helmet
		struct FrameVFXSlot { RE::BGSReferenceEffect* vfx{}; const char* nodeName{}; float wait{ 0.0f }; };
		std::vector<FrameVFXSlot> frameVFX;
		RE::BGSMod::Attachment::Mod* torsoTesla{};
		RE::BGSMod::Attachment::Mod* torsoNoUpgrade{};
		RE::BGSKeyword* kwPAFurniture{};
		RE::BGSKeyword* kwDisableImpactLand{};
		RE::EffectSetting* shieldMaster{};
	} fx;

	template <class T>
	T* Get(RE::TESFormID a_local)
	{
		auto dh = RE::TESDataHandler::GetSingleton();
		return dh ? dh->LookupForm<T>(a_local, kPlugin) : nullptr;
	}

	bool LoadForms()
	{
		fx.charge = Get<RE::ActorValueInfo>(0x22B6);
		fx.pieces = Get<RE::ActorValueInfo>(0x22AA);
		fx.suppressExplosion = Get<RE::ActorValueInfo>(0x233F);
		fx.retaliationDamage = Get<RE::ActorValueInfo>(0x2319);
		fx.paralysisBuildup = Get<RE::ActorValueInfo>(0x2324);
		fx.cloakActive = Get<RE::ActorValueInfo>(0x235E);
		fx.powerSource = RE::TESForm::GetFormByID<RE::ActorValueInfo>(0x0000035C);
		fx.energyResist = RE::TESForm::GetFormByID<RE::ActorValueInfo>(0x000002EB);
		const RE::TESFormID tierIDs[21] = { 0, 0x22BE, 0x22D9, 0x22DA, 0x22DB, 0x22DC, 0x22DD, 0x22DE, 0x22DF, 0x22E0, 0x22E1,
			0x22E2, 0x22E3, 0x22E4, 0x22E5, 0x22E6, 0x22E7, 0x22F5, 0x22F6, 0x22F7, 0x22F8 };
		int tiers = 0;
		for (int i = 1; i <= 20; ++i) tiers += (fx.tiers[i] = Get<RE::SpellItem>(tierIDs[i])) != nullptr;
		// 4 spark-NIF bands (Add/Remove only at 75% / 50% / 25% crossings)
		fx.bandSpells[1] = fx.tiers[1];   // 0x22BE (75-100%, no spark MODL)
		fx.bandSpells[2] = fx.tiers[6];   // 0x22DD (50-75%,  ShieldTesla_Low_VFXS.nif)
		fx.bandSpells[3] = fx.tiers[11];  // 0x22E2 (25-50%,  ShieldTesla_Medium_VFXS.nif)
		fx.bandSpells[4] = fx.tiers[16];  // 0x22E7 (0-25%,   ShieldTesla_High_VFXS.nif)
		fx.bandShaders[1] = Get<RE::TESEffectShader>(0x22AC);
		fx.bandShaders[2] = Get<RE::TESEffectShader>(0x22F0);
		fx.bandShaders[3] = Get<RE::TESEffectShader>(0x22FE);
		fx.bandShaders[4] = Get<RE::TESEffectShader>(0x2303);
		// 5 ESP-driven keyframes at 0%(T20 0x2307), 25%(T16 0x2303), 50%(T11 0x22FE), 75%(T6 0x22F0), 100%(T1 0x22AC)
		const RE::TESFormID kfIDs[5] = { 0x2307, 0x2303, 0x22FE, 0x22F0, 0x22AC };
		fx.anyKeyframeFill = false;
		for (int k = 0; k < 5; ++k) {
			if (auto* efsh = Get<RE::TESEffectShader>(kfIDs[k])) {
				const auto& d = efsh->data;
				auto& kf = fx.keyframes[k];
				kf.fillR = static_cast<float>(d.fillColor1 & 0xFFu) / 255.0f;
				kf.fillG = static_cast<float>((d.fillColor1 >> 8) & 0xFFu) / 255.0f;
				kf.fillB = static_cast<float>((d.fillColor1 >> 16) & 0xFFu) / 255.0f;
				kf.fillAlpha = d.fillAlphaPersistentPercent;
				kf.edgeR = static_cast<float>(d.edgeColor & 0xFFu) / 255.0f;
				kf.edgeG = static_cast<float>((d.edgeColor >> 8) & 0xFFu) / 255.0f;
				kf.edgeB = static_cast<float>((d.edgeColor >> 16) & 0xFFu) / 255.0f;
				kf.edgeAlpha = d.edgeAlphaPersistentPercent;
				kf.edgeExp = d.edgeExponentValue;
				if (kf.fillAlpha > 0.0f) fx.anyKeyframeFill = true;
			}
		}
		fx.hitShader = Get<RE::TESEffectShader>(0x22EB);           // EffectShader_PowerArmor_X01_ShieldTesla_Hit
		fx.breakShader = Get<RE::TESEffectShader>(0x22B0);         // EffectShader_PowerArmor_X01_ShieldTesla_Break
		fx.rechargeStartShader = Get<RE::TESEffectShader>(0x230A); // EffectShader_PowerArmor_X01_ShieldTesla_RechargeStart
		fx.depletedShader = Get<RE::TESEffectShader>(0x2310);      // EffectShader_PowerArmor_X01_ShieldTesla_Depleted
		fx.breakSpell = Get<RE::SpellItem>(0x22C2);
		fx.depleted = Get<RE::SpellItem>(0x230E);
		fx.depletedDebuff = Get<RE::SpellItem>(0x2311);
		fx.buff = Get<RE::SpellItem>(0x22BC);
		fx.hit = Get<RE::SpellItem>(0x22E9);
		fx.rechargeStart = Get<RE::SpellItem>(0x230D);
		fx.paralysis = Get<RE::SpellItem>(0x233E);
		fx.stagger = Get<RE::SpellItem>(0x234A);
		fx.disintegration = Get<RE::SpellItem>(0x2371);
		fx.arcSpell = Get<RE::SpellItem>(0x2365);
		fx.arcProjectile = Get<RE::BGSProjectile>(0x2366);
		fx.ambientArcProjectile = Get<RE::BGSProjectile>(0x2441);
		if (!fx.ambientArcProjectile) fx.ambientArcProjectile = fx.arcProjectile;
		fx.shieldHitImpact = Get<RE::BGSExplosion>(0x243F);  // Explosion_PowerArmor_X01_ShieldTesla_HitImpact (disc + core + merged starburst sparks)
		fx.fpRechargeSweep = Get<RE::BGSExplosion>(0x2443);  // Explosion_PowerArmor_X01_ShieldTesla_FPSweep (ShieldTesla_FPRechargeSweep.nif)
		fx.groundSparkExpl = fx.shieldHitImpact;             // reuse our own palette-matched NIF for ground/enemy impacts too (no vanilla aqua sparks)
		if (fx.shieldHitImpact) {
			fx.shieldHitImpact->data.force = 0.0f;
			fx.shieldHitImpact->data.damage = 0.0f;
			fx.shieldHitImpact->data.innerRadius = 15.0f;
			fx.shieldHitImpact->data.outerRadius = 35.0f;
		}
		for (auto* p : { fx.arcProjectile, fx.ambientArcProjectile }) {
			if (p) {
				const float dur = std::max(0.12f, cfg.boltDuration);
				p->data.fadeOutTime = dur * 0.78f;  // smooth fade-out across the bolt's on-screen duration
				p->data.muzzleFlashDuration = std::min(0.18f, dur * 0.45f);
			}
		}
		fx.explosion = Get<RE::BGSExplosion>(0x22A9);
		fx.shieldHitImpact = Get<RE::BGSExplosion>(0x243F);  // Explosion_PowerArmor_X01_ShieldTesla_HitImpact (uses same tuned tiny blue light)
		fx.xmarker = RE::TESForm::GetFormByID(0x0000003B);
		fx.sdBreak = Get<RE::BGSSoundDescriptorForm>(0x2317);
		fx.sdCritical = Get<RE::BGSSoundDescriptorForm>(0x22C7);
		fx.sdDepleted = Get<RE::BGSSoundDescriptorForm>(0x22C5);
		fx.sdHit = Get<RE::BGSSoundDescriptorForm>(0x22C6);
		fx.sdIntensity = Get<RE::BGSSoundDescriptorForm>(0x2313);
		fx.sdRecharge = Get<RE::BGSSoundDescriptorForm>(0x2314);
		fx.sdRecharged = Get<RE::BGSSoundDescriptorForm>(0x2316);
		fx.sdRechargeStart = Get<RE::BGSSoundDescriptorForm>(0x2321);
		fx.sdActive = Get<RE::BGSSoundDescriptorForm>(0x231D);
		fx.sdArc = RE::TESForm::GetFormByID<RE::BGSSoundDescriptorForm>(0x00148B9E);  // MGEF 0x2361 release sound
		if (!fx.sdArc) fx.sdArc = fx.sdHit;  // fallback to custom ShieldTesla_Hit electric zap sound
		REX::INFO("cloak audio/fx: arcSound={}, groundSpark={}", fx.sdArc ? "ok" : "missing", fx.groundSparkExpl ? "ok" : "missing");
		fx.immune = Get<RE::BGSListForm>(0x2347);
		fx.veryResistant = Get<RE::BGSListForm>(0x2345);
		fx.resistant = Get<RE::BGSListForm>(0x2348);
		fx.vulnerable = Get<RE::BGSListForm>(0x2349);
		fx.paTreatAs = fx.vulnerable;
		fx.melee1H = RE::TESForm::GetFormByID<RE::BGSKeyword>(0x0004A0A4);
		fx.melee2H = RE::TESForm::GetFormByID<RE::BGSKeyword>(0x0004A0A5);
		fx.unarmed = RE::TESForm::GetFormByID<RE::BGSKeyword>(0x0005240E);
		// AEGISArtObjectVFXDelayScript's MGEFs: piece effect -> its visual effect + delay
		const struct { RE::TESFormID mgef, rfct; float wait; } glows[] = {
			{ 0x0002, 0x2377, 1.2f },  // helmet
			{ 0x0028, 0x2378, 0.0f },  // torso (Tesla)
			{ 0x0029, 0x237B, 0.2f },  // left leg
			{ 0x002A, 0x237C, 0.4f },  // right leg
			{ 0x002B, 0x237A, 1.0f },  // right arm
			{ 0x002C, 0x2379, 0.8f },  // left arm
			{ 0x008B, 0x2375, 0.0f },  // torso (no upgrade)
		};
		for (auto& g : glows) {
			auto mgef = Get<RE::EffectSetting>(g.mgef);
			auto vfx = Get<RE::BGSReferenceEffect>(g.rfct);
			if (mgef && vfx) fx.glows.push_back({ mgef, vfx, g.wait });
		}
		const struct { RE::TESFormID rfct; const char* node; float wait; } frameSlots[] = {
			{ 0x2375, "X01_Torso_NoUpgrade:0",      0.00f },  // plain X-01 torso fan
			{ 0x2378, "X01_Torso_Tesla_GlowBlue:0", 0.00f },  // Tesla torso ONLY (X01_Torso.nif also has X01_Torso_Tesla:0!)
			{ 0x237B, "X01_LegLeft_Tesla:0",   0.06f },  // Tesla left leg lights/FX
			{ 0x237C, "X01_LegRight_Tesla:0",  0.12f },  // Tesla right leg lights/FX
			{ 0x2379, "X01_ArmLeft_Tesla:0",   0.18f },  // Tesla left arm lights/FX
			{ 0x237A, "X01_ArmRight_Tesla:0",  0.24f },  // Tesla right arm lights/FX
			{ 0x2377, "X01_Helmet_Tesla:0",    0.30f },  // Tesla helmet lights/FX
		};
		for (auto& fs : frameSlots) {
			if (auto* v = Get<RE::BGSReferenceEffect>(fs.rfct)) {
				fx.frameVFX.push_back({ v, fs.node, fs.wait });
			}
		}
		fx.torsoTesla = Get<RE::BGSMod::Attachment::Mod>(0x0037);
		fx.torsoNoUpgrade = Get<RE::BGSMod::Attachment::Mod>(0x214D);
		fx.kwPAFurniture = RE::TESForm::GetFormByID<RE::BGSKeyword>(0x0003430B);  // FurnitureTypePowerArmor
		fx.kwDisableImpactLand = RE::TESForm::GetFormByEditorID<RE::BGSKeyword>("DisableImpactLandExplosionKeyword");
		fx.shieldMaster = Get<RE::EffectSetting>(0x22B7);  // MagicEffect_PowerArmor_X01_ShieldTesla_Master
		REX::INFO("frame VFX: {}/7 slots loaded, torso mods {}/{}", fx.frameVFX.size(), fx.torsoTesla ? "ok" : "missing", fx.torsoNoUpgrade ? "ok" : "missing");
		int bands = 0;
		for (int i = 1; i <= 4; ++i) bands += (fx.bandShaders[i] != nullptr);
		REX::INFO("records: shield AV {}, pieces AV {}, vfx bands {}/4 (fill {}), hit shader {}, beam proj {}, tiers {}/20, explosion {}, arcs {}, sounds {}, paralysis lists {}, piece glows {}",
			fx.charge ? "ok" : "MISSING", fx.pieces ? "ok" : "MISSING", bands, fx.anyKeyframeFill ? "on" : "off", fx.hitShader ? "ok" : "missing",
			fx.arcProjectile ? "ok" : "missing", tiers, fx.explosion ? "ok" : "missing",
			fx.arcSpell ? "ok" : "missing", fx.sdHit && fx.sdBreak ? "ok" : "missing", fx.immune && fx.vulnerable ? "ok" : "missing", fx.glows.size());
		return fx.charge && fx.pieces;
	}

	// ------------------------------------------------------------------ helpers shared by the systems
	// Simulation clock: advances only when the game is not in menu mode (mirrors Papyrus StartTimer/Utility.Wait).
	using Clock = std::chrono::steady_clock;
	float g_simTime{ 0.0f };
	Clock::time_point g_lastReal{ Clock::now() };

	bool InMenuMode()
	{
		if (auto* ui = RE::UI::GetSingleton(); ui && ui->menuMode) return true;
		if (auto* main = RE::Main::GetSingleton(); main && main->freezeTime) return true;  // tfc 1 freeze-time
		return false;
	}

	float AdvanceSimTime(float& a_dt)
	{
		const auto now = Clock::now();
		const float rawDt = std::clamp(std::chrono::duration<float>(now - g_lastReal).count(), 0.0f, 0.25f);
		g_lastReal = now;
		if (!InMenuMode()) {
			const float gtm = std::clamp(RE::BSTimer::QGlobalTimeMultiplier(), 0.0f, 10.0f);
			const float dt = rawDt * gtm;
			g_simTime += dt;
			a_dt = dt;
		} else {
			a_dt = 0.0f;
		}
		return g_simTime;
	}

	float Now() { return g_simTime; }

	std::recursive_mutex g_lock;
	std::unordered_set<RE::TESFormID> g_tagged;  // death watcher: touched by Tesla lightning
	std::unordered_map<RE::TESFormID, float> g_blastTagged;  // hit by a Tesla blast just now (its damage effect's death effect)
	struct Pulse { RE::ObjectRefHandle ref; float next; int left; };
	std::vector<Pulse> g_pulses;

	bool InList(RE::BGSListForm* a_list, RE::Actor* a_actor, bool a_pa)
	{
		if (!a_list) return false;
		if (a_pa && a_list == fx.paTreatAs) return true;
		return HasKeywordInList(a_actor, a_list);
	}

	// AEGISLightningCloakScript.CacheSlot: first match (immune, very resistant, resistant, vulnerable, standard)
	int CloakClass(RE::Actor* a_actor, bool& a_immune)
	{
		const bool pa = RE::PowerArmor::ActorInPowerArmor(*a_actor);
		a_immune = false;
		if (InList(fx.immune, a_actor, pa)) { a_immune = true; return 0; }
		if (InList(fx.veryResistant, a_actor, pa)) return 3;
		if (InList(fx.resistant, a_actor, pa)) return 2;
		if (InList(fx.vulnerable, a_actor, pa)) return 1;
		return 0;
	}

	// AEGISMeleeRetaliationScript.ClassifyAttacker: last match wins (vulnerable < resistant < very resistant), immune apart
	int RetaliationClass(RE::Actor* a_actor, bool& a_immune)
	{
		const bool pa = RE::PowerArmor::ActorInPowerArmor(*a_actor);
		auto match = [&](RE::BGSListForm* l) { return l && (HasKeywordInList(a_actor, l) || (l == fx.paTreatAs && pa)); };
		int cls = 0;
		if (match(fx.vulnerable)) cls = 1;
		if (match(fx.resistant)) cls = 2;
		if (match(fx.veryResistant)) cls = 3;
		a_immune = match(fx.immune);
		return cls;
	}

	float AfterEnergyResist(RE::Actor* a_actor, float a_damage)
	{
		const float er = GetAV(a_actor, fx.energyResist);
		return er > 0.0f ? a_damage * (1.0f - std::min(0.85f, er / (er + 100.0f))) : a_damage;
	}

	void FlashEnemyImpact(RE::Actor* a_enemy, float t, float a_dur = 0.22f);

	void ParalysisRoll(RE::Actor* a_actor, float a_step, float a_bonus)
	{
		if (!fx.paralysisBuildup || !fx.paralysis) return;
		const float current = GetAV(a_actor, fx.paralysisBuildup);
		const float effective = std::max(0.0f, current + a_bonus);
		if (RandF(0.0f, 100.0f) < effective) {
			CastSpell(fx.paralysis, a_actor, a_actor, a_actor);
			SetAV(a_actor, fx.paralysisBuildup, 0.0f);
			FlashEnemyImpact(a_actor, Now(), 3.2f);  // keep shocked EFSH on for full 3s paralysis duration
		} else if (a_step != 0.0f && current < 100.0f) {
			SetAV(a_actor, fx.paralysisBuildup, std::min(100.0f, current + a_step));
		}
	}

	// AEGISDeathEffectScript (+ ElectrocutionRagdoll), for whoever the lightning touched
	void OnTaggedDeath(RE::Actor* a_dead)
	{
		const int roll = RandI(1, 100);
		if (roll <= cfg.vaporizeChance) {
			CastSpell(fx.disintegration, a_dead, a_dead);
		} else if (roll <= cfg.vaporizeChance + cfg.ragdollChance) {
			g_pulses.push_back({ a_dead->GetHandle(), Now(), cfg.ragdollPulses });
		}
	}

	void PulseTick(float a_now)
	{
		for (auto& p : g_pulses) {
			if (p.left <= 0 || a_now < p.next) continue;
			if (auto ref = p.ref.get()) {
				float rx = RandF(-1.0f, 1.0f), ry = RandF(-1.0f, 1.0f);
				const float rz = RandF(0.0f, cfg.ragdollVerticalBias * 2.0f);
				const float len = std::sqrt(rx * rx + ry * ry);
				if (len > 0.001f) { rx /= len; ry /= len; }
				ApplyHavokImpulse(ref.get(), rx, ry, rz, cfg.ragdollImpulse);
				p.next = a_now + cfg.ragdollInterval;
				--p.left;
			} else {
				p.left = 0;
			}
		}
		std::erase_if(g_pulses, [](const Pulse& p) { return p.left <= 0; });
	}

	template <class F>
	void ForEachActor(F&& a_fn)
	{
		if (auto player = RE::PlayerCharacter::GetSingleton()) a_fn(player);
		if (auto lists = RE::ProcessLists::GetSingleton()) {
			for (auto& h : lists->highActorHandles) {
				if (auto a = h.get()) a_fn(a.get());
			}
		}
	}

	RE::TESObjectREFR* Marker(RE::ObjectRefHandle& a_handle, RE::Actor* a_at)
	{
		auto ref = a_handle.get();
		if (ref) return ref.get();
		if (auto placed = PlaceAtMe(a_at, fx.xmarker)) {
			a_handle = placed->GetHandle();
			return placed;
		}
		return nullptr;
	}

	void DeleteMarker(RE::ObjectRefHandle& a_handle)
	{
		if (auto ref = a_handle.get()) {
			ref->Disable();
			ref->SetDelete(true);
		}
		a_handle = {};
	}

	// the explosion's damage effect carries the death effect: whoever it kills right away is disintegrated
	void TagBlast(RE::Actor* a_source, float a_now, float a_radius = 160.0f)
	{
		ForEachActor([&](RE::Actor* c) {
			if (c == a_source || c->IsDead(false) || Dist(a_source, c) > a_radius) return;
			if (GetAV(c, fx.pieces) >= 6.0f) return;  // the blast's effects skip full Tesla sets
			g_blastTagged[c->GetFormID()] = a_now + 1.5f;
		});
	}

	// ------------------------------------------------------------------ one shield wearer
	struct HitEvent
	{
		float damage;        // what the hit would have done to health
		bool  melee;
		bool  absorbed;      // zeroed by the shield
		RE::ObjectRefHandle aggressor;
		RE::NiPoint3 hitPos{};
		bool  hasHitPos{ false };
	};

	struct Wearer
	{
		RE::ObjectRefHandle handle;
		RE::TESFormID   id{};
		bool  started{ false };
		// AEGISShieldScript state
		int   vfxBand{ 0 };            // 0=off, 1=75-100%(no sparks), 2=50-75%(Low), 3=25-50%(Med), 4=0-25%(High)
		int   pendingRemoveBand{ 0 };  // old band kept alive until new band's ShaderReferenceEffect hits Update (0-frame gap)
		bool  removePendingBand{ false };
		float vfxCharge{ 100.0f };
		RE::ShaderReferenceEffect* activeBandSre{};
		RE::TESEffectShader*       activeBandEfsh{};
		void*                      activeBandEsd{};
		int   vfxLogBucket{ -1 };      // telemetry: log once per 10% charge bucket
		float lastCharge{ 100.0f };
		float timeSinceLastHit{ 0.0f };
		bool  recharging{ false };
		bool  rechargingFromZero{ false };
		bool  rechargeStartPending{ false };
		float rechargeStartAt{ 0.0f };
		Sound rechargeLoop, lowLoop, depletedLoop, intensity, active;
		float lastVolume{ -1.0f };
		float pending{ 0.0f };
		bool  bufferOpen{ false };
		float bufferFlushAt{ 0.0f };
		bool  buffOn{ false };
		bool  hitFlashOn{ false };
		float hitFlashAlpha{ 1.0f };
		float hitFlashUntil{ 0.0f }, breakSpellUntil{ 0.0f }, rechargePulseUntil{ 0.0f };
		float lastMeleeDamage{ 0.0f };
		float maxHealth{ 0.0f };
		int   maxHealthTicks{ 0 };
		bool  powered{ false };
		float nextTick{ 0.0f };
		std::vector<HitEvent> hits;
		// AEGISLightningCloakScript state
		float nextBolt{ 0.0f };
		float nextAmbientArc[8]{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		bool  ambientInit{ false };
		float nextAmbientSound{ 0.0f };
		float cloakLastCharge{ -1.0f };
		RE::ObjectRefHandle target;
		int   targetUses{ 0 };
		int   cloakTick{ 0 };
		RE::ObjectRefHandle src, chainSrc;
		bool  cloakFlag{ false };
		// Constant lightning beam slots (slot 0: wearer -> beamTarget; slot 1: beamChainFrom -> beamChainTo)
		RE::ObjectRefHandle beamTarget, beamChainFrom, beamChainTo;
		float nextBeamDraw{ 0.0f };
		// AEGISImpactWaveScript state
		float lastFallTime{ 0.0f };
		float fallStartZ{ 0.0f };
	};

	std::unordered_map<RE::TESFormID, Wearer> g_wearers;
	std::atomic<std::uint32_t> g_wearerCount{ 0 };

	float Clamp(float a_v) { return std::clamp(a_v, 0.0f, 100.0f); }

	float MaxHealth(Wearer& w, RE::Actor* a)
	{
		if (w.maxHealth <= 0.0f) w.maxHealth = GetBaseAV(a, HealthAV());
		return w.maxHealth;
	}

	float DamageMultiplier(Wearer& w, RE::Actor* a)  // charge points per point of damage
	{
		const float mh = MaxHealth(w, a);
		return (mh <= 0.0f || cfg.healthFraction <= 0.0f) ? 1.0f : 100.0f / (cfg.healthFraction * mh);
	}

	float EffectiveRechargeTime(Wearer& w, RE::Actor* a)
	{
		if (!cfg.rechargeHealthScaling || cfg.rechargeReferenceHealth <= 0.0f) return cfg.rechargeTime;
		const float ratio = std::max(1.0f, MaxHealth(w, a) / cfg.rechargeReferenceHealth);
		return cfg.rechargeTime * (1.0f + (ratio - 1.0f) * cfg.rechargeScalingDampening);
	}

	bool Powered(RE::Actor* a)
	{
		const bool power = !fx.powerSource || GetAV(a, fx.powerSource) > 0.0f;
		return power && GetAV(a, fx.pieces) >= cfg.requiredPieces;
	}

	bool IsShieldBandShader(RE::TESEffectShader* a_efsh)
	{
		if (!a_efsh) return false;
		for (int i = 1; i <= 4; ++i) {
			if (fx.bandShaders[i] == a_efsh) return true;
		}
		return false;
	}

	bool IsOverlayElectricShader(RE::TESEffectShader* a_efsh)
	{
		return a_efsh && (a_efsh == fx.hitShader || a_efsh == fx.breakShader ||
			a_efsh == fx.rechargeStartShader || a_efsh == fx.depletedShader);
	}

	// Instant erratic arc-snap UV offsets on BSEffectShaderData (+0x58 fUOffset, +0x5C fVOffset,
	// verified 1.11.240 at TESEffectShader::UpdateEffectShaderData 0x00449F32 / 0x00449F43).
	// Zero smooth scrolling: snaps instantaneously to a fresh random UV position every fUVJitterInterval.
	void ApplyDynamicUV(void* a_esd, float a_time, float a_chaos)
	{
		if (!a_esd || !cfg.dynamicUV) return;
		const float baseInterval = std::max(0.015f, cfg.uvJitterInterval);
		const float interval = baseInterval / (1.0f + 0.65f * std::clamp(a_chaos, 0.0f, 1.0f));
		const auto step = static_cast<std::uint32_t>(std::floor(a_time / interval));
		auto hash01 = [](std::uint32_t x) -> float {
			x ^= x >> 16;
			x *= 0x7FEB352Du;
			x ^= x >> 15;
			x *= 0x846CA68Bu;
			x ^= x >> 16;
			return static_cast<float>(x & 0xFFFFu) / 65536.0f;
		};
		auto p = reinterpret_cast<std::uintptr_t>(a_esd);
		*reinterpret_cast<float*>(p + 0x58) = hash01(step * 2654435761u + 0x13579BDFu);  // fUOffset
		*reinterpret_cast<float*>(p + 0x5C) = hash01(step * 2246822519u + 0x2468ACE1u);  // fVOffset
	}

	// Modulate one live BSEffectShaderData for the continuous shield strength shader (runs right after
	// ShaderReferenceEffect::Update -> TESEffectShader::UpdateEffectShaderData so engine writes never clobber it).
	// Interpolates smoothly across the 5 ESP-driven keyframes (0%, 25%, 50%, 75%, 100%), adds HDR overbright
	// compensation so high fEdgeExponent stays crisp/electric instead of dim, and drives dynamic UV motion.
	void ModulateShieldESD(void* a_esd, RE::TESEffectShader* a_efsh, float charge)
	{
		if (!a_esd || !a_efsh) return;
		const float t = Now();
		const float pos = std::clamp(charge / 25.0f, 0.0f, 4.0f);
		const int idx = std::min(static_cast<int>(pos), 3);
		const float frac = pos - static_cast<float>(idx);
		const auto& a = fx.keyframes[idx];
		const auto& b = fx.keyframes[idx + 1];
		auto lerp = [](float x, float y, float u) { return x + (y - x) * u; };

		const float expVal = lerp(a.edgeExp, b.edgeExp, frac);
		float topFade = 1.0f;
		if (cfg.fadeTopPercent > 0.0f && charge > 100.0f - cfg.fadeTopPercent) {
			topFade = std::clamp((100.0f - charge) / cfg.fadeTopPercent, 0.0f, 1.0f);
		}
		float cr = lerp(a.edgeR, b.edgeR, frac);
		float cg = lerp(a.edgeG, b.edgeG, frac);
		float cb = lerp(a.edgeB, b.edgeB, frac);
		if (cfg.criticalColorShift && cfg.criticalThreshold > 0.0f && charge < cfg.criticalThreshold) {
			const float u = std::clamp(1.0f - (charge / cfg.criticalThreshold), 0.0f, 1.0f);
			cr = lerp(cr, cfg.criticalRimR, u);
			cg = lerp(cg, cfg.criticalRimG, u);
			cb = lerp(cb, cfg.criticalRimB, u);
		}
		const float expNorm = std::clamp((expVal - 0.3f) / 7.7f, 0.0f, 1.0f);
		const float crackle = 0.5f * std::sin(t * 53.0f) + 0.35f * std::sin(t * 119.0f + 1.3f) + 0.15f * std::sin(t * 237.0f + 2.7f);
		const float hdr = std::max(0.1f, (cfg.rimHDRBoost + cfg.rimHDRHighExpBoost * expNorm) * (1.0f + cfg.rimFlickerAmp * crackle));
		cr *= hdr;
		cg *= hdr;
		cb *= hdr;

		const float targetEdgeAlpha = lerp(a.edgeAlpha, b.edgeAlpha, frac);
		const float baseEdgeAlpha = a_efsh->data.edgeAlphaPersistentPercent;
		auto p = reinterpret_cast<std::uintptr_t>(a_esd);
		*reinterpret_cast<float*>(p + 0x3C) = cr;
		*reinterpret_cast<float*>(p + 0x40) = cg;
		*reinterpret_cast<float*>(p + 0x44) = cb;
		if (baseEdgeAlpha > 0.0001f) {
			const float scale = (targetEdgeAlpha / baseEdgeAlpha) * topFade;
			*reinterpret_cast<float*>(p + 0x48) *= scale;  // RimColor.a (preserves engine pulse)
			*reinterpret_cast<float*>(p + 0x54) *= scale;  // fBaseRimAlpha
		} else {
			*reinterpret_cast<float*>(p + 0x48) = targetEdgeAlpha * topFade;
			*reinterpret_cast<float*>(p + 0x54) = targetEdgeAlpha * topFade;
		}
		*reinterpret_cast<float*>(p + 0x68) = expVal;      // fEdgeExponent

		if (fx.anyKeyframeFill) {
			const float fillHdr = std::max(0.1f, cfg.rimHDRBoost * (1.0f + cfg.rimFlickerAmp * crackle));
			const float targetFillAlpha = lerp(a.fillAlpha, b.fillAlpha, frac);
			const float baseFillAlpha = a_efsh->data.fillAlphaPersistentPercent;
			*reinterpret_cast<float*>(p + 0x2C) = lerp(a.fillR, b.fillR, frac) * fillHdr;
			*reinterpret_cast<float*>(p + 0x30) = lerp(a.fillG, b.fillG, frac) * fillHdr;
			*reinterpret_cast<float*>(p + 0x34) = lerp(a.fillB, b.fillB, frac) * fillHdr;
			if (baseFillAlpha > 0.0001f) {
				const float scale = (targetFillAlpha / baseFillAlpha) * topFade;
				*reinterpret_cast<float*>(p + 0x38) *= scale;  // FillColor.a
				*reinterpret_cast<float*>(p + 0x50) *= scale;  // fBaseFillAlpha
			} else {
				*reinterpret_cast<float*>(p + 0x38) = targetFillAlpha * topFade;
				*reinterpret_cast<float*>(p + 0x50) = targetFillAlpha * topFade;
			}
		}
		ApplyDynamicUV(a_esd, t, 1.0f - std::clamp(charge / 100.0f, 0.0f, 1.0f));
	}

	// Directly re-apply an active band's BSEffectShaderData onto the actor's 3rd-person and 1st-person 3D roots.
	// Verified 1.11.240: TESEffectShader::ApplyEffectShaderData = REL::ID(2197967) (RVA 0x004497B0).
	// Does not touch MODL spark addons; only re-binds BSGeometry::effectShaderData after another EFSH detaches.
	void ApplyShieldESDToActor(RE::Actor* a, RE::TESEffectShader* a_efsh, void* a_esd)
	{
		if (!a || !a_efsh || !a_esd) return;
		using apply_esd_t = void (*)(RE::TESEffectShader*, RE::NiAVObject*, void*, void*);
		static REL::Relocation<apply_esd_t> ApplyEffectShaderData{ REL::ID(2197967) };
		auto* r3 = a->Get3D(false);
		if (r3) ApplyEffectShaderData(a_efsh, r3, a_esd, nullptr);
		auto* r1 = a->Get3D(true);
		if (r1 && r1 != r3) ApplyEffectShaderData(a_efsh, r1, a_esd, nullptr);
	}

	void ModulateHitESD(void* a_esd, float a_alpha)
	{
		if (!a_esd || !cfg.hitFlashScale) return;
		const float alpha = std::clamp(a_alpha, 0.05f, 1.0f);
		auto p = reinterpret_cast<std::uintptr_t>(a_esd);
		*reinterpret_cast<float*>(p + 0x38) *= alpha;  // FillColor.a
		*reinterpret_cast<float*>(p + 0x48) *= alpha;  // RimColor.a
		*reinterpret_cast<float*>(p + 0x50) *= alpha;  // fBaseFillAlpha
		*reinterpret_cast<float*>(p + 0x54) *= alpha;  // fBaseRimAlpha
	}

	// Hook ShaderReferenceEffect::Update (vtable ID 718224, slot 43 / 0x2B / 0x158 verified on 1.11.240 = RVA 0x00B97D00).
	// Runs immediately after TESEffectShader::UpdateEffectShaderData (0x449AC0) every frame before rendering.
	struct ShaderUpdateHook
	{
		static bool Thunk(RE::ShaderReferenceEffect* a_this, float a_delta)
		{
			const bool res = orig(a_this, a_delta);
			if (!a_this || g_wearerCount.load(std::memory_order_relaxed) == 0) return res;
			auto base = reinterpret_cast<std::uintptr_t>(a_this);
			auto efsh = *reinterpret_cast<RE::TESEffectShader**>(base + 0xF0);
			const bool isBand = IsShieldBandShader(efsh);
			const bool isOverlay = IsOverlayElectricShader(efsh);
			if (!efsh || (!isBand && !isOverlay)) return res;
			auto esd = *reinterpret_cast<void**>(base + 0xF8);
			if (!esd) return res;
			auto r = static_cast<RE::ReferenceEffect*>(a_this);
			if (r->finished) return res;
			auto tgt = r->target.get();
			if (!tgt) return res;
			std::scoped_lock l{ g_lock };
			auto it = g_wearers.find(tgt->GetFormID());
			if (it == g_wearers.end() || !it->second.started) return res;
			auto& w = it->second;
			if (isBand) {
				ModulateShieldESD(esd, efsh, w.vfxCharge);
				if (w.vfxBand >= 1 && w.vfxBand <= 4 && efsh == fx.bandShaders[w.vfxBand]) {
					w.activeBandSre = a_this;
					w.activeBandEfsh = efsh;
					w.activeBandEsd = esd;
					if (w.pendingRemoveBand > 0) {
						w.removePendingBand = true;  // new band is live; safe to remove old band on next Tick
					}
					const int bucket = std::clamp(static_cast<int>(w.vfxCharge / 10.0f), 0, 10);
					if (bucket != w.vfxLogBucket) {
						w.vfxLogBucket = bucket;
						auto p = reinterpret_cast<std::uintptr_t>(esd);
						REX::INFO("{:08X}: vfx update band={} charge={:.1f}% exp={:.2f} rimA={:.2f}",
							tgt->GetFormID(), w.vfxBand, w.vfxCharge,
							*reinterpret_cast<float*>(p + 0x68), *reinterpret_cast<float*>(p + 0x48));
					}
				}
			} else if (isOverlay) {
				if (efsh == fx.hitShader && w.hitFlashOn) {
					ModulateHitESD(esd, w.hitFlashAlpha);
				}
				ApplyDynamicUV(esd, Now(), 1.0f);
			}
			return res;
		}
		static inline REL::Relocation<decltype(Thunk)> orig;
	};

	// Hook ShaderReferenceEffect::DetachImpl (vtable ID 718224, slot 67 / 0x43 / 0x218 verified on 1.11.240 = RVA 0x00B98FC0).
	// Whenever a temporary overlay (rechargeStart/hit/break) or an old band detaches and clears BSGeometry::effectShaderData,
	// synchronously re-apply the currently active band's BSEffectShaderData BEFORE DetachImpl returns (0 frames of gap).
	struct ShaderDetachHook
	{
		static void Thunk(RE::ShaderReferenceEffect* a_this)
		{
			orig(a_this);
			if (!a_this || g_wearerCount.load(std::memory_order_relaxed) == 0) return;
			auto r = static_cast<RE::ReferenceEffect*>(a_this);
			auto tgt = r->target.get();
			if (!tgt) return;
			RE::Actor* reattachActor = nullptr;
			RE::TESEffectShader* reattachEfsh = nullptr;
			void* reattachEsd = nullptr;
			{
				std::scoped_lock l{ g_lock };
				auto it = g_wearers.find(tgt->GetFormID());
				if (it == g_wearers.end() || !it->second.started) return;
				auto& w = it->second;
				if (a_this == w.activeBandSre) {
					w.activeBandSre = nullptr;
					w.activeBandEfsh = nullptr;
					w.activeBandEsd = nullptr;
				} else if (w.vfxBand >= 1 && w.vfxBand <= 4 && w.activeBandSre && w.activeBandEfsh && w.activeBandEsd) {
					reattachActor = tgt->As<RE::Actor>();
					reattachEfsh = w.activeBandEfsh;
					reattachEsd = w.activeBandEsd;
				}
			}
			if (reattachActor) {
				ApplyShieldESDToActor(reattachActor, reattachEfsh, reattachEsd);
			}
		}
		static inline REL::Relocation<decltype(Thunk)> orig;
	};

	void SeatShaderUpdateHook()
	{
		constexpr std::size_t kUpdateSlot = 43;  // 0x2B (0x158) ShaderReferenceEffect::Update (0x00B97D00)
		constexpr std::size_t kDetachSlot = 67;  // 0x43 (0x218) ShaderReferenceEffect::DetachImpl (0x00B98FC0)
		REL::Relocation<std::uintptr_t> vtbl{ REL::ID(718224) };
		ShaderUpdateHook::orig = vtbl.write_vfunc(kUpdateSlot, ShaderUpdateHook::Thunk);
		ShaderDetachHook::orig = vtbl.write_vfunc(kDetachSlot, ShaderDetachHook::Thunk);
		REX::INFO("shield shader: hooked ShaderReferenceEffect::Update (slot {}) + DetachImpl (slot {})", kUpdateSlot, kDetachSlot);
	}

	void TriggerFPHitSurge(RE::Actor* a_player, float a_severity, float t);
	void TriggerFPShieldBreak(RE::Actor* a_player, float t);

	void ShowHitFlash(Wearer& w, RE::Actor* a, float t, float a_severity = 0.5f)
	{
		if (a == RE::PlayerCharacter::GetSingleton()) {
			TriggerFPHitSurge(a, a_severity, t);
		}
		if (!fx.hit) return;
		const float sev = std::clamp(a_severity, 0.0f, 1.0f);
		const float alpha = cfg.hitFlashScale ? (cfg.hitFlashMinAlpha + (1.0f - cfg.hitFlashMinAlpha) * sev) : 1.0f;
		const float linger = cfg.hitFlashScale ? (cfg.hitSpellLinger + (std::max(cfg.hitSpellLinger, cfg.hitFlashMaxLinger) - cfg.hitSpellLinger) * sev) : cfg.hitSpellLinger;
		if (!w.hitFlashOn) {
			AddSpell(a, fx.hit);
			w.hitFlashOn = true;
			w.hitFlashAlpha = alpha;
		} else {
			w.hitFlashAlpha = std::max(w.hitFlashAlpha, alpha);
		}
		w.hitFlashUntil = std::max(w.hitFlashUntil, t + linger);
	}

	void UpdateVFX(Wearer& w, RE::Actor* a, float charge)
	{
		int wantBand = 0;
		if (charge > 0.0f && charge < 100.0f) {
			if (charge > 75.0f) wantBand = 1;       // 75-100%: no spark NIF
			else if (charge > 50.0f) wantBand = 2;  // 50-75%:  Low spark NIF
			else if (charge > 25.0f) wantBand = 3;  // 25-50%:  Medium spark NIF
			else wantBand = 4;                      // 0-25%:   High spark NIF
		}
		w.vfxCharge = charge;
		if (wantBand != w.vfxBand) {
			const int oldBand = w.vfxBand;
			w.vfxBand = wantBand;
			if (wantBand > 0 && oldBand > 0) {
				// Keep oldBand alive until wantBand's ShaderReferenceEffect hits Update (0-frame gap)
				if (w.pendingRemoveBand > 0 && w.pendingRemoveBand != wantBand && fx.bandSpells[w.pendingRemoveBand]) {
					RemoveSpell(a, fx.bandSpells[w.pendingRemoveBand]);
				}
				w.pendingRemoveBand = oldBand;
				w.removePendingBand = false;
				if (fx.bandSpells[wantBand]) AddSpell(a, fx.bandSpells[wantBand]);
			} else {
				if (w.pendingRemoveBand > 0 && fx.bandSpells[w.pendingRemoveBand]) {
					RemoveSpell(a, fx.bandSpells[w.pendingRemoveBand]);
				}
				w.pendingRemoveBand = 0;
				w.removePendingBand = false;
				if (wantBand > 0 && fx.bandSpells[wantBand]) AddSpell(a, fx.bandSpells[wantBand]);
				if (oldBand > 0 && fx.bandSpells[oldBand]) RemoveSpell(a, fx.bandSpells[oldBand]);
				if (wantBand == 0) {
					w.activeBandSre = nullptr;
					w.activeBandEfsh = nullptr;
					w.activeBandEsd = nullptr;
					w.vfxLogBucket = -1;
				}
			}
		}
	}

	void EvaluateShieldState(Wearer& w, RE::Actor* a, float charge)
	{
		charge = Clamp(charge);
		if (!w.powered) charge = 0.0f;
		if (charge > 0.0f) {
			if (fx.buff && !w.buffOn) {
				AddSpell(a, fx.buff);
				w.buffOn = true;
			}
		} else if (fx.buff && w.buffOn) {
			RemoveSpell(a, fx.buff);
			w.buffOn = false;
		}
		UpdateVFX(w, a, charge);
		// intensity drone: louder as the charge falls, gone at 0
		if (charge <= 0.0f) {
			w.intensity.Stop();
			w.active.Stop();
			return;
		}
		if (fx.sdIntensity) {
			if (!w.intensity.Active()) {
				w.intensity.Play(fx.sdIntensity, a);
				w.lastVolume = -1.0f;
			}
			const float volume = 1.0f - charge / 100.0f;
			if (w.intensity.Active() && volume != w.lastVolume) {
				w.intensity.SetVolume(volume);
				w.lastVolume = volume;
			}
		}
		if (fx.sdActive && !w.active.Active()) w.active.Play(fx.sdActive, a);
	}

	void CancelFPRechargeSweep();

	void InterruptRecharge(Wearer& w)
	{
		w.recharging = false;
		w.rechargeLoop.Stop();
		if (auto* p = RE::PlayerCharacter::GetSingleton(); p && w.id == p->GetFormID()) {
			CancelFPRechargeSweep();
		}
	}

	void ResetRechargeClock(Wearer& w)
	{
		w.timeSinceLastHit = 0.0f;
		if (w.recharging) InterruptRecharge(w);
		else if (w.rechargeStartPending) w.rechargeStartPending = false;
	}

	void TriggerShieldDepletion(Wearer& w, RE::Actor* a, float t, bool a_suppressExplosion = false)
	{
		if (fx.breakSpell) {
			AddSpell(a, fx.breakSpell);
			w.breakSpellUntil = t + cfg.breakSpellLinger;
		}
		const bool suppressAV = fx.suppressExplosion && GetAV(a, fx.suppressExplosion) > 0.0f;
		if (suppressAV) {
			SetAV(a, fx.suppressExplosion, 0.0f);
		}
		if (!a_suppressExplosion && !suppressAV && fx.explosion) {
			PlaceAtMe(a, fx.explosion);
			TagBlast(a, t);
		}
		PlayOnce(fx.sdBreak, a);
		if (a == RE::PlayerCharacter::GetSingleton()) {
			TriggerFPShieldBreak(a, t);
		}
		w.lowLoop.Stop();
		if (fx.sdDepleted && !w.depletedLoop.Active()) w.depletedLoop.Play(fx.sdDepleted, a);
		if (fx.depleted && !HasSpell(a, fx.depleted)) AddSpell(a, fx.depleted);
		if (fx.depletedDebuff && !HasSpell(a, fx.depletedDebuff)) AddSpell(a, fx.depletedDebuff);
		DamageValue(a, fx.powerSource, cfg.breakPowerDrain);
	}

	void AddToBuffer(Wearer& w, float a_amount, float t)
	{
		w.pending += a_amount;
		if (!w.bufferOpen) {
			w.bufferOpen = true;
			w.bufferFlushAt = t + cfg.bufferTime;
		}
	}

	void FlushBuffer(Wearer& w, RE::Actor* a, float t)
	{
		if (w.pending > 0.0f) {
			const float current = GetAV(a, fx.charge);
			const float next = Clamp(current - w.pending);
			DamageValue(a, fx.powerSource, cfg.hitPowerDrain);
			if (next <= 0.0f && current > 0.0f) {
				TriggerShieldDepletion(w, a, t);
			} else if (next > 0.0f && next <= cfg.criticalThreshold && current > cfg.criticalThreshold) {
				if (fx.sdCritical && !w.lowLoop.Active()) w.lowLoop.Play(fx.sdCritical, a);
			}
			SetAV(a, fx.charge, next);
			w.lastCharge = next;
			EvaluateShieldState(w, a, next);
		}
		w.pending = 0.0f;
		w.bufferOpen = false;
	}

	// AEGISMeleeRetaliationScript, natively (no spell cast, no AV hand-off)
	void Retaliate(RE::Actor* a_wearer, RE::Actor* a_attacker, float a_basis)
	{
		if (!a_attacker || a_attacker->IsDead(false) || a_basis <= 0.0f) return;
		bool immune = false;
		const int cls = RetaliationClass(a_attacker, immune);
		const float damage = a_basis * (cfg.retPct[cls] / 100.0f);
		if (damage > 0.0f) {
			const float effective = AfterEnergyResist(a_attacker, damage);
			if (effective > 0.0f) {
				DamageValue(a_attacker, HealthAV(), effective);
				if (a_attacker->IsDead(false)) {
					if (fx.disintegration && RandI(1, 100) <= cfg.vaporizeChance) {
						CastSpell(fx.disintegration, a_attacker, a_attacker);
					}
					return;
				}
			}
			if (fx.stagger) CastSpell(fx.stagger, a_attacker, a_attacker, a_wearer);
		}
		if (!immune) ParalysisRoll(a_attacker, cfg.retStep[cls], cfg.retBonus[cls]);
	}

	void Start(Wearer& w, RE::Actor* a, float t)
	{
		w.started = true;
		w.lastCharge = Clamp(GetAV(a, fx.charge));
		if (!a->IsInCombat()) w.timeSinceLastHit = std::max(cfg.partialBreakDelay, cfg.fullBreakDelay);  // instant recharge eligible
		w.maxHealth = GetBaseAV(a, HealthAV());
		w.powered = Powered(a);
		if (!w.powered) {
			if (w.recharging) InterruptRecharge(w);
			w.rechargeStartPending = false;
		}
		// whatever a save carried over (or the old Papyrus version left): start from a clean slate, then evaluate
		for (int i = 1; i <= 20; ++i) {
			if (HasSpell(a, fx.tiers[i])) RemoveSpell(a, fx.tiers[i]);
		}
		for (auto s : { fx.hit, fx.breakSpell, fx.rechargeStart }) {
			if (HasSpell(a, s)) RemoveSpell(a, s);
		}
		if (w.lastCharge > 0.0f) {
			for (auto s : { fx.depleted, fx.depletedDebuff }) {
				if (HasSpell(a, s)) RemoveSpell(a, s);
			}
		}
		w.buffOn = HasSpell(a, fx.buff);
		w.vfxBand = 0;
		w.vfxCharge = w.lastCharge;
		EvaluateShieldState(w, a, w.lastCharge);
		if (w.lastCharge <= 0.0f && fx.sdDepleted && HasSpell(a, fx.depleted)) w.depletedLoop.Play(fx.sdDepleted, a);  // broken when saved
		w.nextTick = t + cfg.tickInterval;
		if (cfg.cloak && fx.cloakActive) {
			SetAV(a, fx.cloakActive, 1.0f);
			w.cloakFlag = true;
		}
		REX::INFO("{:08X}: Aegis shield up ({:.0f}%, powered={}, pieces={:.0f}, battery={:.0f}, combat={})",
			a->GetFormID(), w.lastCharge, w.powered, GetAV(a, fx.pieces), GetAV(a, fx.powerSource), a->IsInCombat());
	}

	// OnEffectFinish: the full set came off / the wearer is gone
	void Finish(Wearer& w, RE::Actor* a)
	{
		InterruptRecharge(w);
		w.depletedLoop.Stop();
		w.lowLoop.Stop();
		w.intensity.Stop();
		w.active.Stop();
		DeleteMarker(w.src);
		DeleteMarker(w.chainSrc);
		if (!a) return;
		for (int i = 1; i <= 20; ++i) {
			if (HasSpell(a, fx.tiers[i])) RemoveSpell(a, fx.tiers[i]);
		}
		for (auto s : { fx.buff, fx.breakSpell, fx.hit, fx.rechargeStart, fx.depleted, fx.depletedDebuff }) {
			if (HasSpell(a, s)) RemoveSpell(a, s);
		}
		SetAV(a, fx.charge, 0.0f);
		if (w.cloakFlag) SetAV(a, fx.cloakActive, 0.0f);
		REX::INFO("{:08X}: Aegis shield off", a->GetFormID());
	}

	void SpawnGroundSpark(RE::Actor* a_owner, const RE::NiPoint3& a_pos, float t, RE::Actor* a_follow = nullptr, const RE::NiPoint3* a_normal = nullptr);
	void StartFPRechargeSweep(RE::Actor* a_player, float t, float a_duration = 1.50f);
	void StartFPRechargeBlink(RE::Actor* a_player, float t);

	// AEGISShieldScript.OnHit's work for the hits the hook recorded
	void ProcessHits(Wearer& w, RE::Actor* a, float t)
	{
		if (w.hits.empty()) return;
		auto hits = std::move(w.hits);
		w.hits.clear();
		for (auto& h : hits) {
			if (h.melee) {
				if (h.damage > 0.0f) ResetRechargeClock(w);
				float basis = h.damage;
				if (basis > 0.0f) w.lastMeleeDamage = basis;
				else basis = w.lastMeleeDamage;
				if (auto ref = h.aggressor.get()) Retaliate(a, ref->As<RE::Actor>(), basis);
				PlayOnce(fx.sdHit, a);
				if (fx.shieldHitImpact && h.hasHitPos) SpawnGroundSpark(a, h.hitPos, t, a);
				const float meleeCost = h.damage > 0.0f ? (h.damage * DamageMultiplier(w, a) * cfg.meleeCostMultiplier) : 0.0f;
				ShowHitFlash(w, a, t, meleeCost / 100.0f);
				if (meleeCost > 0.0f) {
					AddToBuffer(w, meleeCost, t);
					const float provisional = Clamp(GetAV(a, fx.charge) - w.pending);
					if (provisional <= 0.0f) FlushBuffer(w, a, t);  // instant break on lethal hit
					else EvaluateShieldState(w, a, provisional);
				}
			} else if (h.absorbed) {
				ResetRechargeClock(w);
				PlayOnce(fx.sdHit, a);
				if (fx.shieldHitImpact && h.hasHitPos) SpawnGroundSpark(a, h.hitPos, t, a);
				const float shieldCost = h.damage * DamageMultiplier(w, a);
				ShowHitFlash(w, a, t, shieldCost / 100.0f);
				AddToBuffer(w, shieldCost, t);
				const float provisional = Clamp(GetAV(a, fx.charge) - w.pending);
				if (provisional <= 0.0f) FlushBuffer(w, a, t);  // instant break on lethal hit
				else EvaluateShieldState(w, a, provisional);
			} else if (h.damage > 0.0f) {
				ResetRechargeClock(w);  // broken / unpowered: the hit still restarts the recharge delay
			}
		}
	}

	// AEGISShieldScript.OnTimer (every fTickInterval)
	void ShieldTick(Wearer& w, RE::Actor* a, float t)
	{
		const float raw = GetAV(a, fx.charge);
		const float charge = Clamp(raw);
		if (charge != raw) SetAV(a, fx.charge, charge);
		if (++w.maxHealthTicks >= 25) {
			w.maxHealthTicks = 0;
			w.maxHealth = GetBaseAV(a, HealthAV());
		}
		w.powered = Powered(a);
		if (!w.powered) {
			if (w.recharging) InterruptRecharge(w);
			w.rechargeStartPending = false;
		}
		if (charge < w.lastCharge) {
			ResetRechargeClock(w);
			if (charge <= 0.0f && w.lastCharge > 0.0f) {
				TriggerShieldDepletion(w, a, t);
			} else if (charge > 0.0f && charge <= cfg.criticalThreshold && w.lastCharge > cfg.criticalThreshold) {
				if (fx.sdCritical && !w.lowLoop.Active()) w.lowLoop.Play(fx.sdCritical, a);
			}
		} else {
			w.timeSinceLastHit += cfg.tickInterval;
		}
		w.lastCharge = charge;
		if (!w.recharging && !w.rechargeStartPending && charge < 100.0f && w.powered) {
			const float wait = charge <= 0.0f ? cfg.fullBreakDelay : cfg.partialBreakDelay;
			if (w.timeSinceLastHit >= wait) {
				PlayOnce(fx.sdRechargeStart, a);
				w.rechargeStartPending = true;
				w.rechargeStartAt = t + cfg.rechargeLeadIn;
			}
		}
		EvaluateShieldState(w, a, w.lastCharge);
	}

	// Smooth per-frame recharge (full frame-rate shader fade & intensity drone glide)
	void RechargeFrame(Wearer& w, RE::Actor* a, float a_dt)
	{
		if (!w.recharging || !w.powered || a_dt <= 0.0f) return;
		float next = Clamp(w.lastCharge + (100.0f / EffectiveRechargeTime(w, a)) * a_dt);
		if (next >= 100.0f) {
			next = 100.0f;
			w.recharging = false;
			w.rechargingFromZero = false;
			w.rechargeLoop.Stop();
			PlayOnce(fx.sdRecharged, a);
			if (a == RE::PlayerCharacter::GetSingleton()) StartFPRechargeBlink(a, Now());
			REX::INFO("{:08X}: shield recharged (100%)", a->GetFormID());
		}
		SetAV(a, fx.charge, next);
		w.lastCharge = next;
		EvaluateShieldState(w, a, next);
	}

	void StartRechargeProcess(Wearer& w, RE::Actor* a, float t)
	{
		w.recharging = true;
		w.rechargingFromZero = (w.lastCharge <= 0.01f);
		REX::INFO("{:08X}: shield recharge start ({:.0f}%, fromZero={})", a->GetFormID(), w.lastCharge, w.rechargingFromZero);
		if (fx.sdRecharge) w.rechargeLoop.Play(fx.sdRecharge, a);
		w.depletedLoop.Stop();
		w.lowLoop.Stop();
		if (HasSpell(a, fx.depleted)) RemoveSpell(a, fx.depleted);
		if (HasSpell(a, fx.depletedDebuff)) RemoveSpell(a, fx.depletedDebuff);
		if (fx.rechargeStart) {
			AddSpell(a, fx.rechargeStart);
			w.rechargePulseUntil = t + cfg.rechargeStartSpellLinger;
		}
		if (a == RE::PlayerCharacter::GetSingleton()) {
			const float rem = std::clamp(EffectiveRechargeTime(w, a) * (1.0f - w.lastCharge / 100.0f), 0.70f, 1.80f);
			StartFPRechargeSweep(a, t, rem);
		}
	}

	// ------------------------------------------------------------------ the lightning cloak (per wearer)
	bool ValidTarget(RE::Actor* a_wearer, RE::Actor* a)
	{
		if (!a || a == a_wearer || a->IsDead(false) || a->IsDisabled() || !a->Get3D()) return false;
		if (a->boolFlags.all(RE::Actor::BOOL_FLAGS::kIsCommandedActor)) return false;
		return a->GetHostileToActor(a_wearer);
	}

	RE::Actor* RandomTarget(RE::Actor* a_wearer, RE::TESObjectREFR* a_from, float a_radius, RE::Actor* a_exclude, bool a_inCombat)
	{
		std::vector<RE::Actor*> pool;
		ForEachActor([&](RE::Actor* c) {
			if (c != a_exclude && ValidTarget(a_wearer, c) && Dist(a_from, c) <= a_radius && (!a_inCombat || c->IsInCombat())) pool.push_back(c);
		});
		return pool.empty() ? nullptr : pool[RandI(0, static_cast<int>(pool.size()) - 1)];
	}

	RE::Actor* RandomTargetExcluding(RE::Actor* a_wearer, RE::TESObjectREFR* a_from, float a_radius,
		const std::unordered_set<RE::TESFormID>& a_exclude, bool a_inCombat)
	{
		std::vector<RE::Actor*> pool;
		ForEachActor([&](RE::Actor* c) {
			if (!a_exclude.contains(c->GetFormID()) && ValidTarget(a_wearer, c) && Dist(a_from, c) <= a_radius && (!a_inCombat || c->IsInCombat())) {
				pool.push_back(c);
			}
		});
		return pool.empty() ? nullptr : pool[RandI(0, static_cast<int>(pool.size()) - 1)];
	}

	bool Strike(RE::Actor* a_target, float a_damage, float a_paralysisScale = 1.0f)
	{
		if (fx.charge && GetAV(a_target, fx.charge) > 0.0f) return false;  // AEGISLightningBoltEffectScript: shielded
		bool immune = false;
		const int cls = CloakClass(a_target, immune);
		g_tagged.insert(a_target->GetFormID());  // the death watcher
		const float effective = AfterEnergyResist(a_target, a_damage);
		if (effective > 0.0f) DamageValue(a_target, HealthAV(), effective);
		if (a_target->IsDead(false)) return true;
		if (!immune && a_paralysisScale > 0.0f) ParalysisRoll(a_target, cfg.cloakStep[cls] * a_paralysisScale, cfg.cloakBonus[cls]);
		return false;
	}

	// Live root-beam tracker: keeps spawned BeamProjectile roots glued to the wearer's moving armor bone every frame
	// Live elastic two-point beam tracker: ShieldTesla_Beam.nif is a BSProceduralLightningController NIF with
	// root 'ElectricalTrapBeam' and tip 'BeamEnd'. Updating both every frame gives true elastic two-point pinning
	// (start glued to moving armor bone / enemy chest / ground; end glued to moving enemy chest / ground / fork tip).
	struct AnchoredBeam
	{
		RE::ObjectRefHandle proj;
		RE::ObjectRefHandle startActor;  // if valid: use bone (startBoneIdx >= 0) or chest (startBoneIdx == -2)
		int   startBoneIdx{ -1 };        // >=0: armor bone; -2: actor chest; -1: fixed startPos
		RE::NiPoint3 startPos{};
		RE::ObjectRefHandle endActor;    // if valid: actor chest; else fixed endPos
		RE::NiPoint3 endPos{};
		float scale{ 0.45f };
		float bornAt{ 0.0f };
		float expireAt{ 0.0f };
	};
	std::vector<AnchoredBeam> g_anchoredBeams;

	RE::NiPoint3 CloakBonePos(RE::Actor* a_wearer, int a_boneIdx)
	{
		if (auto* root = a_wearer->Get3D(false)) {
			static const RE::BSFixedString kBones[2]{ "LArm_UpperArm", "RArm_UpperArm" };
			static const RE::BSFixedString kFallback[2]{ "LArm_Collarbone", "RArm_Collarbone" };
			for (int k = 0; k < 2; ++k) {
				if (auto* n = root->GetObjectByName(kBones[(a_boneIdx + k) & 1])) {
					return n->world.translate;
				}
			}
			for (int k = 0; k < 2; ++k) {
				if (auto* n = root->GetObjectByName(kFallback[(a_boneIdx + k) & 1])) {
					return n->world.translate;
				}
			}
		}
		const auto ap = a_wearer->GetPosition();
		return RE::NiPoint3(ap.x, ap.y, ap.z + 100.0f);
	}

	void ApplyElasticBeamEnds(RE::TESObjectREFR* a_proj, const RE::NiPoint3& a_start, const RE::NiPoint3& a_end, float /*a_scale*/)
	{
		static const RE::BSFixedString kBeamEnd{ "BeamEnd" };
		const float dx = a_end.x - a_start.x;
		const float dy = a_end.y - a_start.y;
		const float dz = a_end.z - a_start.z;
		const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
		if (len < 1.0f) return;
		// Keep root scale at 1.0 so BeamProjectile::Update's unscaled BeamEnd length always lands 1:1 on the impact point
		const float scl = 1.0f;
		// Build right-handed orthonormal rotation with entry[1] (+Y) = fwd = normalize(a_end - a_start)
		const float fx = dx / len, fy = dy / len, fz = dz / len;
		float ux = 0.0f, uy = 0.0f, uz = 1.0f;
		if (std::fabs(fz) > 0.99f) { ux = 1.0f; uz = 0.0f; }
		float rx = fy * uz - fz * uy;
		float ry = fz * ux - fx * uz;
		float rz = fx * uy - fy * ux;
		const float rlen = std::sqrt(rx * rx + ry * ry + rz * rz);
		if (rlen > 0.0001f) { rx /= rlen; ry /= rlen; rz /= rlen; }
		const float upx = ry * fz - rz * fy;
		const float upy = rz * fx - rx * fz;
		const float upz = rx * fy - ry * fx;
		const RE::NiMatrix3 rot(
			rx,  ry,  rz,  0.0f,
			fx,  fy,  fz,  0.0f,
			upx, upy, upz, 0.0f);
		a_proj->data.location.x = a_start.x;
		a_proj->data.location.y = a_start.y;
		a_proj->data.location.z = a_start.z;
		a_proj->data.angle.x = -std::asin(std::clamp(fz, -1.0f, 1.0f));
		a_proj->data.angle.y = 0.0f;
		a_proj->data.angle.z = std::atan2(fx, fy);
		// Clamp BeamProjectile::range to exact len so upward/bounced/chained bolts never overshoot past an enemy
		if (auto* proj = a_proj->As<RE::Projectile>()) {
			proj->range = len;
		}
		if (auto* p3d = a_proj->Get3D()) {
			p3d->local.rotate = rot;
			p3d->world.rotate = rot;
			p3d->SetLocalScale(scl);
			p3d->SetWorldScale(scl);
			p3d->SetLocalTranslate(a_start);
			p3d->SetWorldTranslate(a_start);
			if (auto* endNode = p3d->GetObjectByName(kBeamEnd)) {
				// Divide local BeamEnd distance by scale so world length stays exact while thickness scales down by scl
				endNode->SetLocalTranslate(RE::NiPoint3(0.0f, len / scl, 0.0f));
				endNode->SetWorldTranslate(a_end);
			}
		}
	}

	// Auto-cleaned impact spark/flare refs (Explosion_PowerArmor_X01_ShieldTesla_HitImpact 0x243F -> ShieldTesla_HitImpact.nif).
	// Explicitly disabled + deleted after 0.28s so IPCT-derived NIFs never freeze in mid-air; shield hits follow the wearer.
	struct ImpactSpark
	{
		RE::ObjectRefHandle ref;
		RE::ObjectRefHandle follow;  // if valid: keep attached at follow->GetPosition() + offset while alive
		RE::NiPoint3 offset{};
		float bornAt{ 0.0f };
		float expireAt{ 0.0f };
		float uvU{ 0.0f };
		float uvV{ 0.0f };
		float sparkRoll{ 0.0f };
		bool  seen3D{ false };
		RE::NiPoint3 sparkDir{ 0.0f, 0.0f, 1.0f };
	};
	std::vector<ImpactSpark> g_groundSparks;

	// Havok physics raycast (same LOS engine path as vanilla projectiles) -> exact hit position & surface normal N
	// Starts 28 units outside the pauldron and rejects any hit on the wearer's own 3D or within 65 units of the wearer's PA cylinder!
	bool RaycastSurface(RE::Actor* a_actor, const RE::NiPoint3& a_start, const RE::NiPoint3& a_end,
		RE::NiPoint3& a_outPos, RE::NiPoint3& a_outNormal)
	{
		if (!a_actor || !fx.ambientArcProjectile) return false;
		const float dx = a_end.x - a_start.x, dy = a_end.y - a_start.y, dz = a_end.z - a_start.z;
		const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
		if (len < 40.0f) return false;
		const float push = 28.0f / len;
		const RE::NiPoint3 rayStart(a_start.x + dx * push, a_start.y + dy * push, a_start.z + dz * push);
		RE::bhkPickData pick;
		pick.SetStartEnd(rayStart, a_end);
		RE::CombatUtilities::CalculateProjectileLOS(a_actor, fx.ambientArcProjectile, pick);
		if (!pick.HasHit()) return false;
		const float frac = std::clamp(pick.GetHitFraction(), 0.0f, 1.0f);
		const RE::NiPoint3 hp(
			rayStart.x + (a_end.x - rayStart.x) * frac,
			rayStart.y + (a_end.y - rayStart.y) * frac,
			rayStart.z + (a_end.z - rayStart.z) * frac);
		// Strictly forbid hitting the wearer's own Power Armor (within 65 units XY of wearer center or wearer's own 3D)
		const auto ap = a_actor->GetPosition();
		const float hdx = hp.x - ap.x, hdy = hp.y - ap.y;
		if (hdx * hdx + hdy * hdy < 65.0f * 65.0f && hp.z > ap.z + 5.0f && hp.z < ap.z + 165.0f) {
			return false;
		}
		if (auto* hitObj = pick.GetNiAVObject()) {
			if (auto* actor3D = a_actor->Get3D()) {
				for (auto* cur = hitObj; cur; cur = cur->parent) {
					if (cur == actor3D) return false;
				}
			}
		}
		a_outPos = hp;
		float nx = pick.result.normal.x;
		float ny = pick.result.normal.y;
		float nz = pick.result.normal.z;
		const float nlen = std::sqrt(nx * nx + ny * ny + nz * nz);
		if (nlen > 0.001f) {
			nx /= nlen; ny /= nlen; nz /= nlen;
		} else {
			nx = 0.0f; ny = 0.0f; nz = 1.0f;
		}
		// Ensure normal faces back toward incoming bolt ray (prevents inverted normals on thin/double-sided walls)
		if (dx * nx + dy * ny + dz * nz > 0.0f) {
			nx = -nx; ny = -ny; nz = -nz;
		}
		a_outNormal = RE::NiPoint3(nx, ny, nz);
		return true;
	}

	void SpawnGroundSpark(RE::Actor* a_owner, const RE::NiPoint3& a_pos, float t, RE::Actor* a_follow, const RE::NiPoint3* a_normal)
	{
		if (!fx.groundSparkExpl || !a_owner) return;
		const RE::NiPoint3 surfN = a_normal ? *a_normal : RE::NiPoint3(0.0f, 0.0f, 1.0f);
		const RE::NiPoint3 spawnPos(
			a_pos.x + surfN.x * 6.0f,
			a_pos.y + surfN.y * 6.0f,
			a_pos.z + surfN.z * 6.0f);
		// Compute physical ricochet reflection direction for the merged 3D starburst sparks inside ShieldTesla_HitImpact.nif
		const auto op = a_owner->GetPosition();
		const float dx = a_pos.x - op.x;
		const float dy = a_pos.y - op.y;
		const float dz = a_pos.z - (op.z + 105.0f);
		RE::NiPoint3 rdir(0.0f, 0.0f, 1.0f);
		if (a_normal) {
			// True surface normal N (walls spray sideways, ceilings spray downward, floors/slopes spray upward)
			const float ilen = std::sqrt(dx * dx + dy * dy + dz * dz);
			if (ilen > 1.0f) {
				const float ix = dx / ilen, iy = dy / ilen, iz = dz / ilen;
				const float idotn = ix * surfN.x + iy * surfN.y + iz * surfN.z;
				const float rx = ix - 2.0f * idotn * surfN.x;
				const float ry = iy - 2.0f * idotn * surfN.y;
				const float rz = iz - 2.0f * idotn * surfN.z;
				rdir = RE::NiPoint3(surfN.x * 0.65f + rx * 0.35f, surfN.y * 0.65f + ry * 0.35f, surfN.z * 0.65f + rz * 0.35f);
			} else {
				rdir = surfN;
			}
		} else if (a_follow) {
			const float flat = std::sqrt(dx * dx + dy * dy);
			if (flat > 1.0f) rdir = RE::NiPoint3(-dx, -dy, flat * 0.45f);
		} else {
			rdir = RE::NiPoint3(dx, dy, std::max(40.0f, std::fabs(dz)));
		}
		const float rlen = std::sqrt(rdir.x * rdir.x + rdir.y * rdir.y + rdir.z * rdir.z);
		if (rlen > 0.001f) { rdir.x /= rlen; rdir.y /= rlen; rdir.z /= rlen; }

		if (auto* ref = PlaceAtPos(a_owner, fx.groundSparkExpl, spawnPos)) {
			RE::ObjectRefHandle fh{};
			RE::NiPoint3 off{};
			if (a_follow) {
				fh = a_follow->GetHandle();
				const auto fp = a_follow->GetPosition();
				off = RE::NiPoint3(spawnPos.x - fp.x, spawnPos.y - fp.y, spawnPos.z - fp.z);
			}
			// Single EXPL spawn drives impact disc + core flare + merged 3D starburst sparks in frame-locked sync
			g_groundSparks.push_back({ ref->GetHandle(), fh, off, t, t + 0.80f, RandF(0.0f, 1.0f), RandF(0.0f, 1.0f), RandF(0.0f, 6.2831853f), false, rdir });
			REX::DEBUG("impact spawn: ref={:08X} pos=({:.1f},{:.1f},{:.1f}) follow={:08X} dur=0.28s",
				ref->GetFormID(), spawnPos.x, spawnPos.y, spawnPos.z, a_follow ? a_follow->GetFormID() : 0u);
		} else {
			REX::WARN("impact spawn FAILED at ({:.1f},{:.1f},{:.1f})", spawnPos.x, spawnPos.y, spawnPos.z);
		}
	}

	void GroundSparkTick(float t)
	{
		static const RE::BSFixedString kHotBust{ "HotBustFlat:0" };
		static const RE::BSFixedString kHotCore{ "HotBustFlat001:0" };
		static const RE::BSFixedString kSparksNode{ "HitSparks" };
		static const RE::BSFixedString kSparksGeo{ "HitSparks:0" };
		for (auto it = g_groundSparks.begin(); it != g_groundSparks.end();) {
			auto ref = it->ref.get();
			if (!ref || t >= it->expireAt) {
				if (ref) {
					auto* r3d = ref->Get3D();
					REX::DEBUG("impact done: ref={:08X} lived={:.2f}s had3D={}", ref->GetFormID(), t - it->bornAt, r3d != nullptr);
					if (r3d) r3d->flags.flags |= 1ull;
					ref->Disable();
					ref->SetDelete(true);
				}
				it = g_groundSparks.erase(it);
				continue;
			}
			if (auto* r3d = ref->Get3D()) {
				if (!it->seen3D) {
					it->seen3D = true;
					it->bornAt = t;
					it->expireAt = t + 0.28f;
					static int s_sparkLogs = 0;
					if (s_sparkLogs < 3) {
						++s_sparkLogs;
						REX::INFO("impact 3D ready: ref={:08X} sparksNode={} sparksGeo={}",
							ref->GetFormID(), r3d->GetObjectByName(kSparksNode) != nullptr, r3d->GetObjectByName(kSparksGeo) != nullptr);
					}
				}
				const float life = std::max(0.05f, it->expireAt - it->bornAt);
				const float age = std::max(0.0f, t - it->bornAt);
				const float u = std::clamp(age / life, 0.0f, 1.0f);
				// Instant pop-in (0.30 -> 0.44 in first 16% = ~25ms) + snappy quadratic alpha fade-out
				const float scl = std::max(0.05f, (0.30f + 0.14f * std::min(1.0f, u * 6.0f)) * cfg.boltScale);
				const float baseFade = (u < 0.20f) ? 1.0f : std::pow(std::clamp((1.0f - u) / 0.80f, 0.0f, 1.0f), 2.0f);
				// High-voltage electric blink/strobe (~32 Hz stepped flicker + rapid erratic UV arc jumps)
				const int step = static_cast<int>(age * 32.0f);
				const float h = std::fmod(std::sin(static_cast<float>(step) * 12.9898f + it->uvU * 78.233f) * 43758.5453f, 1.0f);
				const float strobe = (std::fabs(h) < 0.30f) ? 0.18f : 1.0f;
				const float elecFade = baseFade * strobe;
				const float coreFade = baseFade * (0.65f + 0.35f * std::fabs(h));
				r3d->SetLocalScale(scl);
				r3d->SetWorldScale(scl);
				r3d->fadeAmount = baseFade;
				// Fast UV scroll + discrete arc-snap jumps on the radial electricity disc + strobing shader alpha
				auto applyLayer = [&](const RE::BSFixedString& a_name, bool a_scroll, float a_alpha) {
					if (auto* obj = r3d->GetObjectByName(a_name)) {
						if (auto* geom = obj->IsGeometry()) {
							if (auto* prop = static_cast<RE::BSShaderProperty*>(geom->properties[1].get())) {
								prop->SetMaterialAlpha(a_alpha);
								prop->alpha = a_alpha;
								if (a_scroll && prop->material) {
									prop->material->texCoordOffset[0].x = it->uvU + age * 6.5f + static_cast<float>(step) * 0.37f;
									prop->material->texCoordOffset[0].y = it->uvV + age * 4.8f + static_cast<float>(step) * 0.61f;
								}
							}
						}
					}
				};
				applyLayer(kHotBust, true, elecFade);
				applyLayer(kHotCore, false, coreFade);

				// Merged 3D HL2 starburst sparks (HitSparks -> HitSparks:0) oriented along ricochet direction
				const float su = std::clamp(age / 0.14f, 0.0f, 1.0f);
				const float sEase = 1.0f - (1.0f - su) * (1.0f - su);
				const float sWorldScl = 0.12f + 0.38f * sEase;
				const float sLocalScl = sWorldScl / scl;
				const float sAlpha = (su < 0.22f) ? 1.0f : std::pow(std::clamp((1.0f - su) / 0.78f, 0.0f, 1.0f), 2.0f);
				const auto& uz = it->sparkDir;
				float ax = 0.0f, ay = 1.0f, az = 0.0f;
				if (std::fabs(uz.y) > 0.95f) { ax = 1.0f; ay = 0.0f; }
				float rx = ay * uz.z - az * uz.y;
				float ry = az * uz.x - ax * uz.z;
				float rz = ax * uz.y - ay * uz.x;
				const float rlen2 = std::sqrt(rx * rx + ry * ry + rz * rz);
				if (rlen2 > 0.0001f) { rx /= rlen2; ry /= rlen2; rz /= rlen2; }
				const float fx2 = uz.y * rz - uz.z * ry;
				const float fy2 = uz.z * rx - uz.x * rz;
				const float fz2 = uz.x * ry - uz.y * rx;
				const float cr = std::cos(it->sparkRoll), sr = std::sin(it->sparkRoll);
				const float rrx = rx * cr + fx2 * sr, rry = ry * cr + fy2 * sr, rrz = rz * cr + fz2 * sr;
				const float rfx = -rx * sr + fx2 * cr, rfy = -ry * sr + fy2 * cr, rfz = -rz * sr + fz2 * cr;
				const RE::NiMatrix3 srot(
					rrx,  rry,  rrz,  0.0f,
					rfx,  rfy,  rfz,  0.0f,
					uz.x, uz.y, uz.z, 0.0f);
				if (auto* sn = r3d->GetObjectByName(kSparksNode)) {
					sn->flags.flags &= ~1ull;
					sn->local.rotate = srot;
					sn->world.rotate = srot;
					sn->SetLocalScale(sLocalScl);
					sn->SetWorldScale(sWorldScl);
					sn->worldBound.fRadius = 100.0f;
				}
				if (auto* sg = r3d->GetObjectByName(kSparksGeo)) {
					sg->flags.flags &= ~1ull;
					sg->world.rotate = srot;
					sg->SetWorldScale(sWorldScl);
					sg->worldBound.fRadius = 100.0f;
					if (auto* geom = sg->IsGeometry()) {
						if (auto* prop = static_cast<RE::BSShaderProperty*>(geom->properties[1].get())) {
							prop->SetMaterialAlpha(sAlpha);
							prop->alpha = sAlpha;
						}
					}
				}
				if (auto fref = it->follow.get()) {
					const auto fp = fref->GetPosition();
					const RE::NiPoint3 p(fp.x + it->offset.x, fp.y + it->offset.y, fp.z + it->offset.z);
					ref->data.location.x = p.x;
					ref->data.location.y = p.y;
					ref->data.location.z = p.z;
					r3d->SetLocalTranslate(p);
					r3d->SetWorldTranslate(p);
				}
			}
			++it;
		}
	}

	// First-person Halo-style PA HUD shield visor overlay (attached to PowerArmorGeometry::paDashDials):
	//  - Corner blue vignette scales smoothly with shield damage (0% at full -> stronger as shield depletes, fades back down during recharge)
	//  - At recharge START: bottom-to-top lightning sweep synced to recharge duration with smooth fade-in & fade-out
	//  - At recharge END (100%): crisp smooth corner blink
	struct FPRechargeSweep
	{
		RE::ObjectRefHandle ref;
		RE::NiPointer<RE::NiAVObject> attached3D;
		bool  seen3D{ false };
		bool  inHUD{ false };
		bool  sweepActive{ false };
		float sweepBornAt{ 0.0f };
		float sweepDuration{ 1.50f };
		bool  blinkActive{ false };
		float blinkBornAt{ 0.0f };
		bool  hitSurgeActive{ false };
		float hitSurgeBornAt{ 0.0f };
		float hitSurgePeak{ 0.0f };
		bool  breakActive{ false };
		float breakBornAt{ 0.0f };
		float vigScrollU{ 0.0f };
		float vigScrollV{ 0.0f };
		float vigScrollV2{ 0.0f };
		float uvSeed{ 0.0f };
		float damageAlpha{ 0.0f };
		float lastTick{ 0.0f };
	};
	FPRechargeSweep g_fpSweep;

	void CancelFPRechargeSweep()
	{
		g_fpSweep.sweepActive = false;
	}

	void TriggerFPHitSurge(RE::Actor* a_player, float a_severity, float t)
	{
		if (!fx.fpRechargeSweep || !a_player) return;
		const float sev = std::clamp(a_severity, 0.15f, 1.0f);
		g_fpSweep.hitSurgeActive = true;
		g_fpSweep.hitSurgeBornAt = t;
		g_fpSweep.hitSurgePeak = std::max(g_fpSweep.hitSurgePeak, 0.45f + 0.55f * sev);
	}

	void TriggerFPShieldBreak(RE::Actor* a_player, float t)
	{
		if (!fx.fpRechargeSweep || !a_player) return;
		g_fpSweep.breakActive = true;
		g_fpSweep.breakBornAt = t;
	}

	void SetEffectAlpha(RE::BSShaderProperty* a_prop, float a_alpha, float a_baseScale = -1.0f)
	{
		if (!a_prop) return;
		const float clamped = std::clamp(a_alpha, 0.0f, 1.0f);
		if (a_baseScale >= 0.0f && a_prop->material) {
			// Linear intensity via fBaseColorScale (+0x84, verified Todd's Treat 0x27ca020) without double-squaring alpha
			a_prop->SetMaterialAlpha(1.0f);
			a_prop->alpha = 1.0f;
			*reinterpret_cast<float*>(reinterpret_cast<std::uintptr_t>(a_prop->material) + 0x84) = a_baseScale * clamped;
		} else {
			a_prop->SetMaterialAlpha(clamped);  // verified in Todd's Treat 0x27cc140: writes BSEffectShaderMaterial::kBaseColor.a (+0x54)
			a_prop->alpha = clamped;
		}
	}

	void StopFPRechargeSweep()
	{
		if (g_fpSweep.attached3D) {
			g_fpSweep.attached3D->flags.flags |= 1ull;
			if (auto* parent = g_fpSweep.attached3D->parent) {
				parent->DetachChild(g_fpSweep.attached3D.get());
			}
			g_fpSweep.attached3D.reset();
		}
		if (auto old = g_fpSweep.ref.get()) {
			if (auto* r3d = old->Get3D()) r3d->flags.flags |= 1ull;
			old->Disable();
			old->SetDelete(true);
		}
		g_fpSweep = {};
	}

	void EnsureFPVisorSpawned(RE::Actor* a_player)
	{
		if (!fx.fpRechargeSweep || !a_player || g_fpSweep.attached3D || g_fpSweep.ref.get()) return;
		auto* cam = RE::PlayerCamera::GetSingleton();
		if (!cam || !cam->cameraRoot) return;
		const auto pos = cam->cameraRoot->world.translate;
		if (auto* ref = PlaceAtPos(a_player, fx.fpRechargeSweep, pos)) {
			g_fpSweep.ref = ref->GetHandle();
			g_fpSweep.seen3D = false;
			g_fpSweep.inHUD = false;
			REX::INFO("FP visor overlay spawned (ref={:08X})", ref->GetFormID());
		}
	}

	void StartFPRechargeSweep(RE::Actor* a_player, float t, float a_duration)
	{
		if (!fx.fpRechargeSweep || !a_player) return;
		g_fpSweep.sweepActive = true;
		g_fpSweep.sweepBornAt = t;
		g_fpSweep.sweepDuration = std::clamp(a_duration, 0.60f, 2.00f);
		g_fpSweep.uvSeed = RandF(0.0f, 1.0f);
		auto* cam = RE::PlayerCamera::GetSingleton();
		if (cam && cam->QCameraEquals(RE::CameraState::kFirstPerson)) {
			EnsureFPVisorSpawned(a_player);
		}
		REX::INFO("FP recharge sweep started (dur={:.2f}s, attached={})", g_fpSweep.sweepDuration, g_fpSweep.attached3D != nullptr);
	}

	void StartFPRechargeBlink(RE::Actor* a_player, float t)
	{
		if (!fx.fpRechargeSweep || !a_player) return;
		g_fpSweep.blinkActive = true;
		g_fpSweep.blinkBornAt = t;
		auto* cam = RE::PlayerCamera::GetSingleton();
		if (cam && cam->QCameraEquals(RE::CameraState::kFirstPerson)) {
			EnsureFPVisorSpawned(a_player);
		}
		REX::INFO("FP recharge completion blink triggered");
	}

	void FPRechargeSweepTick(float t)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto wit = player ? g_wearers.find(player->GetFormID()) : g_wearers.end();
		if (!player || player->IsDead(false) || wit == g_wearers.end() || !wit->second.started) {
			if (g_fpSweep.attached3D || g_fpSweep.ref.get()) StopFPRechargeSweep();
			else g_fpSweep = {};
			return;
		}

		auto* paGeom = RE::PowerArmorGeometry::GetSingleton();
		RE::NiNode* paRoot = paGeom ? (paGeom->paDashDials ? paGeom->paDashDials.get() : paGeom->pipboyPAGlass.get()) : nullptr;
		if (!paRoot) {
			// Player exited Power Armor — tear down HUD attachment cleanly
			if (g_fpSweep.attached3D || g_fpSweep.ref.get()) StopFPRechargeSweep();
			else g_fpSweep = {};
			return;
		}

		const float dt = (g_fpSweep.lastTick > 0.0f) ? std::clamp(t - g_fpSweep.lastTick, 0.0f, 0.10f) : 0.016f;
		g_fpSweep.lastTick = t;

		// Reactive corner blue: rises linearly as shield takes damage (100% -> 0%), glides smoothly back down while recharging
		const float provisional = Clamp(GetAV(player, fx.charge) - wit->second.pending);
		const float depletion = std::clamp(1.0f - provisional / 100.0f, 0.0f, 1.0f);
		const float targetDmgAlpha = depletion;
		const float dampRate = (targetDmgAlpha > g_fpSweep.damageAlpha) ? 14.0f : 8.0f;
		g_fpSweep.damageAlpha += (targetDmgAlpha - g_fpSweep.damageAlpha) * (1.0f - std::exp(-dampRate * dt));
		if (std::fabs(g_fpSweep.damageAlpha - targetDmgAlpha) < 0.001f) g_fpSweep.damageAlpha = targetDmgAlpha;

		float u = 0.0f;
		float age = 0.0f;
		if (g_fpSweep.sweepActive) {
			age = std::max(0.0f, t - g_fpSweep.sweepBornAt);
			u = age / std::max(0.05f, g_fpSweep.sweepDuration);
			if (u >= 1.0f) {
				g_fpSweep.sweepActive = false;
				u = 1.0f;
			}
		}

		float blinkAlpha = 0.0f;
		if (g_fpSweep.blinkActive) {
			const float bAge = std::max(0.0f, t - g_fpSweep.blinkBornAt);
			auto pulse = [](float a_t, float a_start, float a_in, float a_out, float a_peak) {
				const float lt = a_t - a_start;
				if (lt <= 0.0f || lt >= a_in + a_out) return 0.0f;
				const float k = (lt < a_in) ? (lt / a_in) : (1.0f - (lt - a_in) / a_out);
				return a_peak * k * k * (3.0f - 2.0f * k);
			};
			// Single crisp completion flash at 100% shield recharge
			blinkAlpha = pulse(bAge, 0.020f, 0.045f, 0.240f, 0.65f);
			if (bAge >= 0.31f) {
				g_fpSweep.blinkActive = false;
			}
		}

		// #3 Hit-impact visor surge (25ms punch-in, 135ms smooth-out, scaled by hit severity)
		float hitAlpha = 0.0f;
		if (g_fpSweep.hitSurgeActive) {
			const float hAge = std::max(0.0f, t - g_fpSweep.hitSurgeBornAt);
			constexpr float kHitIn = 0.025f;
			constexpr float kHitOut = 0.135f;
			if (hAge < kHitIn) {
				const float k = hAge / kHitIn;
				hitAlpha = g_fpSweep.hitSurgePeak * k * k * (3.0f - 2.0f * k);
			} else if (hAge < kHitIn + kHitOut) {
				const float k = 1.0f - (hAge - kHitIn) / kHitOut;
				hitAlpha = g_fpSweep.hitSurgePeak * k * k;
			} else {
				g_fpSweep.hitSurgeActive = false;
				g_fpSweep.hitSurgePeak = 0.0f;
			}
		}

		// #4 Shield-break overload stutter (0.42s crackling electric collapse)
		float breakAlpha = 0.0f;
		if (g_fpSweep.breakActive) {
			const float brAge = std::max(0.0f, t - g_fpSweep.breakBornAt);
			constexpr float kBreakDur = 0.42f;
			if (brAge < kBreakDur) {
				const float decay = 1.0f - (brAge / kBreakDur);
				const int fstep = static_cast<int>(brAge * 45.0f);
				const float fh = std::sin(static_cast<float>(fstep) * 37.719f + 1.1f) * 43758.5453f;
				const float strobe = ((fh - std::floor(fh)) > 0.35f) ? 1.0f : 0.18f;
				breakAlpha = decay * strobe;
			} else {
				g_fpSweep.breakActive = false;
			}
		}

		// Critical-shield warning heartbeat pulse (< 25% shield, ~2.5 Hz smooth throb on VigGlow + faster arcs)
		float critGlowPulse = 1.0f;
		float critArcBoost = 1.0f;
		if (provisional > 0.0f && provisional < 25.0f && !wit->second.recharging) {
			const float wave = 0.5f + 0.5f * std::sin(t * 15.70796f);  // ~2.5 Hz
			critGlowPulse = 0.62f + 0.58f * wave;
			critArcBoost = 1.45f;
		}

		// Clean upward electric flow across ShieldTesla_Hit.dds (accelerates under damage / critical / hit surge / break)
		const float scrollMul = (1.0f + depletion * 0.6f + hitAlpha * 1.2f + breakAlpha * 2.0f) * critArcBoost;
		g_fpSweep.vigScrollU = 0.0f;
		g_fpSweep.vigScrollV = std::fmod(g_fpSweep.vigScrollV - 3.0f * scrollMul * dt, 100.0f);
		g_fpSweep.vigScrollV2 = std::fmod(g_fpSweep.vigScrollV2 - 1.8f * scrollMul * dt, 100.0f);

		auto* cam = RE::PlayerCamera::GetSingleton();
		const bool inFP = cam && cam->QCameraEquals(RE::CameraState::kFirstPerson);
		const bool wantVisible = inFP && (g_fpSweep.sweepActive || g_fpSweep.blinkActive || g_fpSweep.hitSurgeActive || g_fpSweep.breakActive || g_fpSweep.damageAlpha > 0.002f);

		if (wantVisible && !g_fpSweep.attached3D && !g_fpSweep.ref.get()) {
			EnsureFPVisorSpawned(player);
		}

		auto ref = g_fpSweep.ref.get();
		RE::NiAVObject* r3d = g_fpSweep.attached3D ? g_fpSweep.attached3D.get() : (ref ? ref->Get3D() : nullptr);
		if (!r3d) return;

		static const RE::BSFixedString kSweepNode{ "HotBustFlat" };
		static const RE::BSFixedString kSweepGeo{ "HotBustFlat:0" };
		static const RE::BSFixedString kGlowGeo{ "SweepGlow:0" };
		static const RE::BSFixedString kSweepWakeGeo{ "SweepWake:0" };
		static const RE::BSFixedString kSweepPlasmaGeo{ "SweepPlasma:0" };
		static const RE::BSFixedString kFlashNode{ "HotBustFlat001" };
		static const RE::BSFixedString kFlashGeo{ "HotBustFlat001:0" };
		static const RE::BSFixedString kVigGlowGeo{ "VigGlow:0" };
		static const RE::BSFixedString kVigArc2Geo{ "VigArc2:0" };

		if (!g_fpSweep.seen3D) {
			g_fpSweep.seen3D = true;
			g_fpSweep.attached3D.reset(r3d);
			if (r3d->parent) r3d->parent->DetachChild(r3d);
			r3d->local.translate = RE::NiPoint3(0.0f, 0.0f, 0.0f);
			r3d->local.rotate.MakeIdentity();
			r3d->SetLocalScale(1.0f);
			paRoot->AttachChild(r3d, true);
			g_fpSweep.inHUD = true;
			REX::INFO("FP visor 3D ready: inHUD=true sn={} sg={} glow={} fg={}",
				r3d->GetObjectByName(kSweepNode) != nullptr, r3d->GetObjectByName(kSweepGeo) != nullptr,
				r3d->GetObjectByName(kGlowGeo) != nullptr, r3d->GetObjectByName(kFlashGeo) != nullptr);
		} else if (r3d->parent != paRoot) {
			// Explosion auto-expires after ~1.5s and detaches its 3D — re-attach our kept NiPointer straight back onto paDashDials!
			if (r3d->parent) r3d->parent->DetachChild(r3d);
			r3d->local.translate = RE::NiPoint3(0.0f, 0.0f, 0.0f);
			r3d->local.rotate.MakeIdentity();
			r3d->SetLocalScale(1.0f);
			paRoot->AttachChild(r3d, true);
		}

		if (!wantVisible) {
			r3d->flags.flags |= 1ull;
			return;
		}
		r3d->flags.flags &= ~1ull;
		r3d->fadeAmount = 1.0f;

		// 1) Lightning bolt + faint blur halo (sweeps bottom-to-top during shield recharge)
		if (auto* sn = r3d->GetObjectByName(kSweepNode)) {
			if (g_fpSweep.sweepActive) {
				sn->flags.flags &= ~1ull;
				const float ease = 1.0f - (1.0f - u) * (1.0f - u);
				const float sweepZ = -105.0f + 265.0f * ease;  // full off-screen bottom -> top across PADashDials01 visor
				sn->SetLocalTranslate(RE::NiPoint3(0.0f, 0.0f, sweepZ));

				// Smooth fade-in (0..10%), bottom-bezel ~60ms ignition pop + gentle top cool-down, smooth fade-out (72..100%)
				const float fin = std::clamp(u / 0.10f, 0.0f, 1.0f);
				const float fout = std::clamp((1.0f - u) / 0.28f, 0.0f, 1.0f);
				const float env = (fin * fin * (3.0f - 2.0f * fin)) * (fout * fout * (3.0f - 2.0f * fout));
				const float ignitionPop = (1.0f + 0.40f * std::exp(-age / 0.06f)) * (1.0f - 0.12f * u);

				// Uneven erratic electric crackle V-scroll
				const int step = static_cast<int>(age * 18.0f);
				const float h = std::sin(static_cast<float>(step) * 12.9898f + g_fpSweep.uvSeed * 78.233f) * 43758.5453f;
				const float jitter = (h - std::floor(h)) * 0.85f;
				const float vScroll = g_fpSweep.uvSeed + age * 8.2f + jitter + std::sin(age * 27.0f) * 0.35f;

				if (auto* obj = r3d->GetObjectByName(kSweepGeo)) {
					obj->flags.flags &= ~1ull;
					if (auto* geom = obj->IsGeometry()) {
						if (auto* prop = static_cast<RE::BSShaderProperty*>(geom->properties[1].get())) {
							SetEffectAlpha(prop, env, 3.5f * ignitionPop);
							if (prop->material) {
								prop->material->texCoordOffset[0].x = 0.0f;
								prop->material->texCoordOffset[0].y = vScroll;
							}
						}
					}
				}
				if (auto* obj = r3d->GetObjectByName(kGlowGeo)) {
					obj->flags.flags &= ~1ull;
					if (auto* geom = obj->IsGeometry()) {
						if (auto* prop = static_cast<RE::BSShaderProperty*>(geom->properties[1].get())) {
							SetEffectAlpha(prop, env, 0.32f * ignitionPop);
						}
					}
				}
				if (auto* obj = r3d->GetObjectByName(kSweepWakeGeo)) {
					obj->flags.flags &= ~1ull;
					if (auto* geom = obj->IsGeometry()) {
						if (auto* prop = static_cast<RE::BSShaderProperty*>(geom->properties[1].get())) {
							SetEffectAlpha(prop, env, 0.50f * ignitionPop);
							if (prop->material) {
								prop->material->texCoordOffset[0].x = 0.0f;
								prop->material->texCoordOffset[0].y = vScroll;
							}
						}
					}
				}
				if (auto* obj = r3d->GetObjectByName(kSweepPlasmaGeo)) {
					obj->flags.flags &= ~1ull;
					if (auto* geom = obj->IsGeometry()) {
						if (auto* prop = static_cast<RE::BSShaderProperty*>(geom->properties[1].get())) {
							SetEffectAlpha(prop, env, 0.85f * ignitionPop);
							if (prop->material) {
								prop->material->texCoordOffset[0].x = 0.0f;
								prop->material->texCoordOffset[0].y = vScroll;
							}
						}
					}
				}
			} else {
				sn->flags.flags |= 1ull;
			}
		}

		// 2) Corner electric shield mesh (layered ShieldTesla_Hit.dds + VigGlow): damage + hit surge + break overload + 100% completion flash
		const float vigA = std::clamp(std::max({ g_fpSweep.damageAlpha, blinkAlpha, hitAlpha, breakAlpha }), 0.0f, 1.0f);
		const float vigScale = (g_fpSweep.breakActive || g_fpSweep.hitSurgeActive) ? 2.6f : 1.9f;
		if (auto* fn = r3d->GetObjectByName(kFlashNode)) {
			if (vigA <= 0.002f) {
				fn->flags.flags |= 1ull;
			} else {
				fn->flags.flags &= ~1ull;
				const float jitter = g_fpSweep.breakActive ? (std::sin(t * 95.0f) * 0.18f) : 0.0f;
				if (auto* obj = r3d->GetObjectByName(kFlashGeo)) {
					obj->flags.flags &= ~1ull;
					if (auto* geom = obj->IsGeometry()) {
						if (auto* prop = static_cast<RE::BSShaderProperty*>(geom->properties[1].get())) {
							SetEffectAlpha(prop, vigA, vigScale);
							if (prop->material) {
								prop->material->texCoordOffset[0].x = g_fpSweep.vigScrollU + jitter;
								prop->material->texCoordOffset[0].y = g_fpSweep.vigScrollV - jitter;
							}
							static int s_lastVigBucket = -1;
							const int vb = static_cast<int>(vigA * 5.0f);
							if (vb != s_lastVigBucket) {
								s_lastVigBucket = vb;
								REX::INFO("FP visor vig: charge={:.0f}% vigA={:.2f} scale={:.2f} parentOK={}",
									provisional, vigA, vigScale * vigA, r3d->parent == paRoot);
							}
						}
					}
				}
				if (auto* obj = r3d->GetObjectByName(kVigArc2Geo)) {
					obj->flags.flags &= ~1ull;
					if (auto* geom = obj->IsGeometry()) {
						if (auto* prop = static_cast<RE::BSShaderProperty*>(geom->properties[1].get())) {
							SetEffectAlpha(prop, vigA, vigScale * 0.50f);
							if (prop->material) {
								prop->material->texCoordOffset[0].x = -jitter;
								prop->material->texCoordOffset[0].y = g_fpSweep.vigScrollV2 + jitter;
							}
						}
					}
				}
				if (auto* obj = r3d->GetObjectByName(kVigGlowGeo)) {
					obj->flags.flags &= ~1ull;
					if (auto* geom = obj->IsGeometry()) {
						if (auto* prop = static_cast<RE::BSShaderProperty*>(geom->properties[1].get())) {
							SetEffectAlpha(prop, std::clamp(vigA * critGlowPulse, 0.0f, 1.0f), vigScale * 0.30f);
						}
					}
				}
			}
		}

		RE::NiUpdateData ud{};
		r3d->Update(ud);
	}

	void AnchoredBeamTick(float t)
	{
		for (auto it = g_anchoredBeams.begin(); it != g_anchoredBeams.end();) {
			if (t >= it->expireAt) {
				if (auto pref = it->proj.get()) {
					auto* p3d = pref->Get3D();
					REX::DEBUG("bolt done: ref={:08X} lived={:.2f}s had3D={} finalFade={:.2f} endPos=({:.1f},{:.1f},{:.1f})",
						pref->GetFormID(), t - it->bornAt, p3d != nullptr, p3d ? p3d->fadeAmount : -1.0f,
						it->endPos.x, it->endPos.y, it->endPos.z);
					if (p3d) p3d->flags.flags |= 1ull;
					pref->Disable();
					pref->SetDelete(true);
				}
				it = g_anchoredBeams.erase(it);
				continue;
			}
			auto pref = it->proj.get();
			if (!pref) {
				it = g_anchoredBeams.erase(it);
				continue;
			}
			RE::NiPoint3 s = it->startPos;
			if (it->startBoneIdx != -1) {
				auto sref = it->startActor.get();
				auto* sa = sref ? sref->As<RE::Actor>() : nullptr;
				if (!sa || sa->IsDead(false)) {
					if (auto* p3d = pref->Get3D()) p3d->flags.flags |= 1ull;
					pref->Disable();
					pref->SetDelete(true);
					it = g_anchoredBeams.erase(it);
					continue;
				}
				if (it->startBoneIdx >= 0) {
					s = CloakBonePos(sa, it->startBoneIdx);
				} else {
					const auto p = sa->GetPosition();
					s = RE::NiPoint3(p.x, p.y, p.z + 80.0f);
				}
			}
			RE::NiPoint3 e = it->endPos;
			if (auto eref = it->endActor.get()) {
				if (auto* ea = eref->As<RE::Actor>()) {
					const auto p = ea->GetPosition();
					e = RE::NiPoint3(p.x, p.y, p.z + 80.0f);
				}
			}
			ApplyElasticBeamEnds(pref.get(), s, e, it->scale);
			if (auto* p3d = pref->Get3D()) {
				const float life = std::max(0.05f, it->expireAt - it->bornAt);
				const float u = std::clamp((t - it->bornAt) / life, 0.0f, 1.0f);
				const float fade = (u < 0.4f) ? 1.0f : std::clamp((1.0f - u) / 0.6f, 0.0f, 1.0f);
				p3d->fadeAmount = fade;
			}
			++it;
		}
	}

	// Pure visual beam segment: shooter = a_owner (Actor*) with useOrigin=true, ignoreNearCollisions=true, spell=nullptr.
	void DrawBeamSegment(RE::Actor* a_owner, const RE::NiPoint3& a_from, const RE::NiPoint3& a_to,
		bool /*a_capRange*/ = false, int a_startBone = -1, float t = 0.0f,
		RE::Actor* a_startActor = nullptr, RE::Actor* a_endActor = nullptr, float a_scale = -1.0f,
		RE::BGSProjectile* a_proj = nullptr)
	{
		auto* projForm = a_proj ? a_proj : fx.arcProjectile;
		if (!projForm || !a_owner) return;
		auto cell = a_owner->GetParentCell();
		if (!cell) return;
		const float dx = a_to.x - a_from.x;
		const float dy = a_to.y - a_from.y;
		const float dz = a_to.z - a_from.z;
		const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
		if (len < 1.0f) return;
		const float scl = (a_scale > 0.0f) ? a_scale : cfg.boltScale;
		const float pitch = -std::asin(std::clamp(dz / len, -1.0f, 1.0f));
		const float yaw = std::atan2(dx, dy);
		const auto handleBits = LaunchVisualProjectile(projForm, a_owner, cell, a_from, pitch, yaw);
		if (handleBits != 0) {
			RE::ObjectRefHandle ph;
			std::memcpy(&ph, &handleBits, sizeof(handleBits));
			RE::ObjectRefHandle sa = a_startActor ? a_startActor->GetHandle() : (a_startBone >= 0 ? a_owner->GetHandle() : RE::ObjectRefHandle{});
			RE::ObjectRefHandle ea = a_endActor ? a_endActor->GetHandle() : RE::ObjectRefHandle{};
			const float dur = std::max(0.12f, cfg.boltDuration);
			g_anchoredBeams.push_back({ ph, sa, a_startBone, a_from, ea, a_to, scl, t, t + dur });
			if (auto pref = ph.get()) {
				ApplyElasticBeamEnds(pref.get(), a_from, a_to, scl);
				REX::DEBUG("bolt emit: ref={:08X} from=({:.1f},{:.1f},{:.1f}) to=({:.1f},{:.1f},{:.1f}) len={:.1f} bone={} endActor={:08X} scale={:.2f} dur={:.2f}s",
					pref->GetFormID(), a_from.x, a_from.y, a_from.z, a_to.x, a_to.y, a_to.z, len,
					a_startBone, a_endActor ? a_endActor->GetFormID() : 0u, scl, dur);
			}
		}
	}

	// Single seamless BSProceduralLightningController bolt from root to tip (subdivisions, width, zigzags, and
	// branching forks are driven natively inside ShieldTesla_Beam.nif for 100% continuous geometry with zero joints).
	void DrawJaggedArc(RE::Actor* a_owner, const RE::NiPoint3& a_from, const RE::NiPoint3& a_to,
		int /*a_segments*/, float /*a_jitter*/, int /*a_forks*/, float /*a_groundZ*/, int a_anchorBone = -1, float t = 0.0f,
		RE::Actor* a_startActor = nullptr, RE::Actor* a_endActor = nullptr, float a_scale = -1.0f,
		RE::BGSProjectile* a_proj = nullptr)
	{
		auto* projForm = a_proj ? a_proj : fx.arcProjectile;
		if (!projForm || !a_owner) return;
		const float scl = (a_scale > 0.0f) ? a_scale : cfg.boltScale;
		DrawBeamSegment(a_owner, a_from, a_to, false, a_anchorBone, t, a_startActor, a_endActor, scl, projForm);
	}

	// Brief electric impact hit-flash on struck enemies (auto-removed after 0.22s or on death)
	struct EnemyFlash
	{
		RE::ObjectRefHandle handle;
		float until{ 0.0f };
		bool  paralyzed{ false };
	};
	std::unordered_map<RE::TESFormID, EnemyFlash> g_enemyFlashes;

	void FlashEnemyImpact(RE::Actor* a_enemy, float t, float a_dur)
	{
		if (!fx.hit || !a_enemy || a_enemy->IsDead(false)) return;
		const bool isPara = (a_dur > 1.0f);
		auto* spell = (isPara && fx.bandSpells[4]) ? fx.bandSpells[4] : fx.hit;
		const auto id = a_enemy->GetFormID();
		auto it = g_enemyFlashes.find(id);
		if (it == g_enemyFlashes.end()) {
			AddSpell(a_enemy, spell);
			g_enemyFlashes[id] = { a_enemy->GetHandle(), t + a_dur, isPara };
		} else {
			if (isPara && !it->second.paralyzed) {
				if (HasSpell(a_enemy, fx.hit)) RemoveSpell(a_enemy, fx.hit);
				if (!HasSpell(a_enemy, spell)) AddSpell(a_enemy, spell);
				it->second.paralyzed = true;
			} else if (!it->second.paralyzed && !HasSpell(a_enemy, fx.hit)) {
				AddSpell(a_enemy, fx.hit);
			}
			it->second.until = std::max(it->second.until, t + a_dur);
		}
	}

	void EnemyFlashTick(float t)
	{
		for (auto it = g_enemyFlashes.begin(); it != g_enemyFlashes.end();) {
			auto ref = it->second.handle.get();
			auto a = ref ? ref->As<RE::Actor>() : nullptr;
			if (!a || a->IsDead(false) || t >= it->second.until) {
				if (a) {
					if (HasSpell(a, fx.hit)) RemoveSpell(a, fx.hit);
					if (fx.bandSpells[4] && HasSpell(a, fx.bandSpells[4])) RemoveSpell(a, fx.bandSpells[4]);
				}
				it = g_enemyFlashes.erase(it);
			} else {
				++it;
			}
		}
	}

	// Pick an origin point right inside/on the wearer's Tesla armor (Tank_Armor, pauldrons, or COM)
	RE::NiPoint3 CloakStartPoint(RE::Actor* a_wearer)
	{
		if (auto* root = a_wearer->Get3D(false)) {
			static const RE::BSFixedString kBones[2]{ "LArm_UpperArm", "RArm_UpperArm" };
			const int start = RandI(0, 1);
			for (int k = 0; k < 2; ++k) {
				if (auto* n = root->GetObjectByName(kBones[(start + k) & 1])) {
					return n->world.translate;
				}
			}
		}
		const auto ap = a_wearer->GetPosition();
		return RE::NiPoint3(ap.x, ap.y, ap.z + 100.0f);
	}

	RE::NiPoint3 RandomGroundPointAround(RE::Actor* a_wearer)
	{
		const auto ap = a_wearer->GetPosition();
		const float ang = RandF(0.0f, 6.2831853f);
		const float minR = std::max(40.0f, cfg.groundArcMinDist);
		const float maxR = std::max(minR + 20.0f, std::max(cfg.groundArcMaxDist, cfg.cloakRadius * 0.85f));
		// Square-root distribution gives uniform spatial density across the AoE disc around the wearer
		const float u = RandF(0.0f, 1.0f);
		const float r = std::sqrt(minR * minR + u * (maxR * maxR - minR * minR));
		return RE::NiPoint3(ap.x + std::sin(ang) * r, ap.y + std::cos(ang) * r, ap.z - 2.0f);
	}

	RE::NiPoint3 GroundBouncePoint(const RE::NiPoint3& a_wearerPos, const RE::NiPoint3& a_targetPos)
	{
		const float frac = RandF(0.35f, 0.65f);
		float bx = a_wearerPos.x + (a_targetPos.x - a_wearerPos.x) * frac;
		float by = a_wearerPos.y + (a_targetPos.y - a_wearerPos.y) * frac;
		float dx = a_targetPos.x - a_wearerPos.x;
		float dy = a_targetPos.y - a_wearerPos.y;
		const float flat = std::sqrt(dx * dx + dy * dy);
		if (flat > 1.0f) {
			const float jitter = RandF(-55.0f, 55.0f);
			bx += (-dy / flat) * jitter;
			by += (dx / flat) * jitter;
		}
		return RE::NiPoint3(bx, by, std::min(a_wearerPos.z, a_targetPos.z) - 2.0f);
	}

	int NearestShoulderBone(RE::Actor* a_wearer, const RE::NiPoint3& a_dest)
	{
		const auto lPos = CloakBonePos(a_wearer, 0);
		const auto rPos = CloakBonePos(a_wearer, 1);
		const float dl = (a_dest.x - lPos.x) * (a_dest.x - lPos.x) + (a_dest.y - lPos.y) * (a_dest.y - lPos.y);
		const float dr = (a_dest.x - rPos.x) * (a_dest.x - rPos.x) + (a_dest.y - rPos.y) * (a_dest.y - rPos.y);
		return (dl <= dr) ? 0 : 1;
	}

	bool DrawArcToTarget(RE::Actor* a_wearer, RE::Actor* a_target, float t, bool /*a_queueRestrike*/ = false)
	{
		const auto ap = a_wearer->GetPosition();
		const auto tp = a_target->GetPosition();
		const float groundZ = std::min(ap.z, tp.z);
		const RE::NiPoint3 chest(tp.x, tp.y, tp.z + 80.0f);
		if (Dist(a_wearer, a_target) <= cfg.directArcRadius) {
			const int boneIdx = NearestShoulderBone(a_wearer, chest);
			const auto origin = CloakBonePos(a_wearer, boneIdx);
			DrawJaggedArc(a_wearer, origin, chest, 3, 55.0f, 0, groundZ, boneIdx, t, a_wearer, a_target, cfg.boltScale * RandF(0.95f, 1.25f));
			SpawnGroundSpark(a_wearer, chest, t);
			return true;
		}
		const auto bounce = GroundBouncePoint(ap, tp);
		const int boneIdx = NearestShoulderBone(a_wearer, bounce);
		const auto origin = CloakBonePos(a_wearer, boneIdx);
		const float bounceScl = cfg.boltScale * RandF(0.90f, 1.20f);
		DrawJaggedArc(a_wearer, origin, bounce, 2, 45.0f, 0, groundZ, boneIdx, t, a_wearer, nullptr, bounceScl);
		DrawJaggedArc(a_wearer, RE::NiPoint3(bounce.x, bounce.y, bounce.z + 10.0f), chest, 2, 45.0f, 0, groundZ, -1, t, nullptr, a_target, bounceScl * 0.90f);
		SpawnGroundSpark(a_wearer, bounce, t);
		SpawnGroundSpark(a_wearer, chest, t);
		return false;
	}

	// True ONLY in the [DANGER] detection phase while NOT sneaking (player actively detected by a hostile in combat; never while sneaking, [HIDDEN], or [CAUTION])
	bool InDangerPhase(RE::Actor* a_actor)
	{
		if (!a_actor || !a_actor->IsInCombat() || a_actor->IsSneaking()) return false;
		if (a_actor == RE::PlayerCharacter::GetSingleton()) {
			auto* lists = RE::ProcessLists::GetSingleton();
			if (!lists) return false;
			std::uint32_t losCount = 0;
			const auto det = lists->RequestHighestDetectionLevelAgainstActor(a_actor, losCount);
			return det > 0;
		}
		return true;
	}

	// Independent asynchronous scattered AoE lightning arcs crackling all around the wearer in [DANGER]
	void AmbientArcTick(Wearer& w, RE::Actor* a, float t, bool a_inDanger)
	{
		if (!cfg.cloak || !fx.arcProjectile || cfg.ambientArcCountMax <= 0) return;
		if (!w.powered || !a_inDanger || GetAV(a, fx.charge) <= 0.0f || w.rechargingFromZero) {
			w.ambientInit = false;
			return;
		}
		const int channels = std::clamp(cfg.ambientArcCountMax, 1, 8);
		const float lo = std::max(0.08f, cfg.ambientArcIntervalMin);
		const float hi = std::max(lo + 0.04f, cfg.ambientArcIntervalMax);
		if (!w.ambientInit) {
			w.ambientInit = true;
			for (int c = 0; c < 8; ++c) {
				w.nextAmbientArc[c] = t + RandF(0.03f, hi) * (static_cast<float>(c + 1) / 8.0f);
			}
			return;
		}
		bool fired = false;
		for (int c = 0; c < channels; ++c) {
			if (t < w.nextAmbientArc[c]) continue;
			w.nextAmbientArc[c] = t + RandF(lo, hi);
			auto gp = RandomGroundPointAround(a);
			const int boneIdx = NearestShoulderBone(a, gp);
			const auto origin = CloakBonePos(a, boneIdx);
			RE::NiPoint3 hitPos = gp;
			RE::NiPoint3 hitNormal(0.0f, 0.0f, 1.0f);
			bool hasSurface = false;
			// ~30% probe walls/ceilings/pillars in 3D (falls back to floor raycast if outdoors open sky)
			if (RandF(0.0f, 1.0f) < 0.30f) {
				const float ang = RandF(0.0f, 6.2831853f);
				const float r = std::max(140.0f, cfg.cloakRadius * 0.85f);
				const RE::NiPoint3 probe(origin.x + std::sin(ang) * r, origin.y + std::cos(ang) * r, origin.z + RandF(-20.0f, 220.0f));
				hasSurface = RaycastSurface(a, origin, probe, hitPos, hitNormal);
			}
			if (!hasSurface) {
				// Cast past nominal floor level so slopes, stairs, props, and walls in the path are hit accurately
				const RE::NiPoint3 floorProbe(
					origin.x + (gp.x - origin.x) * 1.35f,
					origin.y + (gp.y - origin.y) * 1.35f,
					gp.z - 140.0f);
				hasSurface = RaycastSurface(a, origin, floorProbe, hitPos, hitNormal);
			}
			DrawJaggedArc(a, origin, hitPos, 2, 40.0f, 0, a->GetPositionZ(), boneIdx, t, a, nullptr, cfg.boltScale * RandF(0.75f, 1.15f), fx.ambientArcProjectile);
			SpawnGroundSpark(a, hitPos, t, nullptr, hasSurface ? &hitNormal : nullptr);
			fired = true;
		}
		if (fired && t >= w.nextAmbientSound) {
			w.nextAmbientSound = t + 0.22f;
			PlayOnce(fx.sdArc, a, 0.55f);
		}
	}

	void BeamTick(Wearer& w, RE::Actor* a, float t, bool a_inDanger)
	{
		if (!cfg.constantLightning || !fx.arcProjectile) return;
		const bool open = w.powered && a_inDanger && GetAV(a, fx.charge) > 0.0f && !w.rechargingFromZero;
		if (!open) {
			w.beamTarget = {};
			w.beamChainFrom = {};
			w.beamChainTo = {};
			return;
		}
		if (t < w.nextBeamDraw) return;
		w.nextBeamDraw = t + cfg.beamRefresh;
		if (auto ref = w.beamTarget.get()) {
			auto tgt = ref->As<RE::Actor>();
			if (tgt && ValidTarget(a, tgt) && Dist(a, tgt) <= cfg.cloakRadius) {
				DrawArcToTarget(a, tgt, t, false);
			} else {
				w.beamTarget = {};
			}
		}
		if (auto fref = w.beamChainFrom.get(), tref = w.beamChainTo.get(); fref && tref) {
			auto fa = fref->As<RE::Actor>(), ta = tref->As<RE::Actor>();
			if (fa && ta && !fa->IsDead(false) && ValidTarget(a, ta) && Dist(fa, ta) <= cfg.chainRadius) {
				const auto fp = fa->GetPosition(), tp = ta->GetPosition();
				DrawBeamSegment(a, RE::NiPoint3(fp.x, fp.y, fp.z + 80.0f), RE::NiPoint3(tp.x, tp.y, tp.z + 80.0f));
			} else {
				w.beamChainFrom = {};
				w.beamChainTo = {};
			}
		} else {
			w.beamChainFrom = {};
			w.beamChainTo = {};
		}
	}

	void CloakTick(Wearer& w, RE::Actor* a, float t, bool a_inDanger)
	{
		if (!w.powered || !a_inDanger) {
			w.cloakLastCharge = -1.0f;
			w.target = {};
			w.beamTarget = {};
			w.beamChainFrom = {};
			w.beamChainTo = {};
			w.nextBolt = t + cfg.idleInterval;
			return;
		}
		const float charge = GetAV(a, fx.charge);
		if (charge <= 0.0f || w.rechargingFromZero) {
			w.cloakLastCharge = charge;
			w.beamTarget = {};
			w.beamChainFrom = {};
			w.beamChainTo = {};
			w.nextBolt = t + cfg.idleInterval;
			return;
		}
		w.cloakLastCharge = charge;
		const float hi = std::max(cfg.boltInterval, cfg.boltIntervalMax);
		w.nextBolt = t + RandF(std::max(0.15f, cfg.boltInterval), std::max(0.15f, hi));
		if (++w.cloakTick >= 10) {
			w.cloakTick = 0;
			w.maxHealth = std::max(w.maxHealth, GetBaseAV(a, HealthAV()));
		}
		// AoE Tesla field:
		//  - Inside fRadius: direct AoE hits (1.0x damage) + tight direct visual bolt & chains.
		//  - Outside fRadius (up to fRadius + fChainRadius): edge-of-AoE ground bounce into enemy at reduced damage (fGroundBounceDamageMult).
		const float mh = MaxHealth(w, a);
		const float rad = std::max(50.0f, cfg.cloakRadius);
		const float outerMax = rad + std::max(100.0f, cfg.chainRadius);
		std::vector<RE::Actor*> inField;
		std::vector<RE::Actor*> outerRing;
		ForEachActor([&](RE::Actor* c) {
			if (!ValidTarget(a, c)) return;
			const float d = Dist(a, c);
			if (d <= rad) inField.push_back(c);
			else if (d <= outerMax) outerRing.push_back(c);
		});
		if (inField.empty() && outerRing.empty()) return;
		PlayOnce(fx.sdArc, a, 0.75f);

		auto doChainFrom = [&](RE::Actor* a_start, float a_baseMult, std::unordered_set<RE::TESFormID>& a_hit) {
			if (!cfg.chain || cfg.maxChainJumps <= 0) return;
			RE::Actor* prev = a_start;
			float mult = a_baseMult;
			const float falloff = std::clamp(cfg.chainFalloffMult, 0.05f, 1.0f);
			for (int jump = 0; jump < cfg.maxChainJumps; ++jump) {
				auto* chained = RandomTargetExcluding(a, prev, cfg.chainRadius, a_hit, true);
				if (!chained) break;
				mult *= falloff;
				const auto pp = prev->GetPosition();
				const auto cp = chained->GetPosition();
				if (fx.arcProjectile) {
					DrawJaggedArc(a, RE::NiPoint3(pp.x, pp.y, pp.z + 80.0f), RE::NiPoint3(cp.x, cp.y, cp.z + 80.0f),
						2, 45.0f, 0, std::min(pp.z, cp.z), -2, t, prev, chained, cfg.boltScale);
				}
				FlashEnemyImpact(chained, t);
				SpawnGroundSpark(a, RE::NiPoint3(cp.x, cp.y, cp.z + 80.0f), t, chained);
				// Only apply extra chain damage if not already hit by the AoE tick
				if (Dist(a, chained) > rad) {
					Strike(chained, mh * cfg.boltHealthPercent * mult, mult);
				}
				a_hit.insert(chained->GetFormID());
				prev = chained;
			}
		};

		std::unordered_set<RE::TESFormID> hitSet;
		// 1) Inside AoE zone: direct hits (1.0x) + tight direct visual bolt + chains
		if (!inField.empty()) {
			RE::Actor* primary = inField[RandI(0, static_cast<int>(inField.size()) - 1)];
			if (fx.arcProjectile) {
				const auto tp = primary->GetPosition();
				const RE::NiPoint3 chest(tp.x, tp.y, tp.z + 80.0f);
				const int boneIdx = NearestShoulderBone(a, chest);
				DrawJaggedArc(a, CloakBonePos(a, boneIdx), chest, 3, 55.0f, 0, std::min(a->GetPositionZ(), tp.z), boneIdx, t, a, primary, cfg.boltScale);
			}
			for (auto* tgt : inField) {
				hitSet.insert(tgt->GetFormID());
				FlashEnemyImpact(tgt, t);
				const auto tp = tgt->GetPosition();
				SpawnGroundSpark(a, RE::NiPoint3(tp.x, tp.y, tp.z + 75.0f), t, tgt);
				Strike(tgt, mh * cfg.boltHealthPercent, 1.0f);
			}
			doChainFrom(primary, 1.0f, hitSet);
		}

		// 2) Outside AoE zone: ground-bounce from edge of AoE zone into an enemy at reduced damage (fGroundBounceDamageMult)
		if (!outerRing.empty()) {
			RE::Actor* outerTgt = outerRing[RandI(0, static_cast<int>(outerRing.size()) - 1)];
			if (!hitSet.contains(outerTgt->GetFormID())) {
				const auto ap = a->GetPosition();
				const auto tp = outerTgt->GetPosition();
				const float dx = tp.x - ap.x;
				const float dy = tp.y - ap.y;
				const float flat = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
				// Bounce point right at the edge of the AoE zone (~88% of fRadius toward the outer enemy)
				const float edgeDist = rad * RandF(0.80f, 0.96f);
				const RE::NiPoint3 edgeBounce(ap.x + (dx / flat) * edgeDist, ap.y + (dy / flat) * edgeDist, std::min(ap.z, tp.z) - 2.0f);
				const RE::NiPoint3 chest(tp.x, tp.y, tp.z + 80.0f);
				if (fx.arcProjectile) {
					const int boneIdx = NearestShoulderBone(a, edgeBounce);
					DrawJaggedArc(a, CloakBonePos(a, boneIdx), edgeBounce, 2, 45.0f, 0, edgeBounce.z, boneIdx, t, a, nullptr, cfg.boltScale);
					DrawJaggedArc(a, RE::NiPoint3(edgeBounce.x, edgeBounce.y, edgeBounce.z + 10.0f), chest, 2, 45.0f, 0, edgeBounce.z, -1, t, nullptr, outerTgt, cfg.boltScale);
				}
				SpawnGroundSpark(a, edgeBounce, t);
				SpawnGroundSpark(a, chest, t, outerTgt);
				FlashEnemyImpact(outerTgt, t);
				const float bounceMult = std::clamp(cfg.groundBounceDamageMult, 0.05f, 1.0f);
				Strike(outerTgt, mh * cfg.boltHealthPercent * bounceMult, bounceMult);
				hitSet.insert(outerTgt->GetFormID());
				doChainFrom(outerTgt, bounceMult, hitSet);
			}
		}
	}

	// ------------------------------------------------------------------ the impact wave ("ImpactLand" anim event + fallback)
	std::atomic<bool> g_impactHookSeated{ false };

	void TriggerImpactWave(Wearer& w, RE::Actor* a, float t, const char* a_via, float a_drop = 0.0f)
	{
		if (!cfg.impactWave || !w.powered || !RE::PowerArmor::ActorInPowerArmor(*a)) return;
		if (fx.kwDisableImpactLand && a->HasKeywordHelper(fx.kwDisableImpactLand, nullptr)) return;
		const float curCharge = GetAV(a, fx.charge);
		if (curCharge <= cfg.impactMinShield) {
			REX::INFO("{:08X}: impact wave ({}) skipped: shield {:.0f} <= min {:.0f}", a->GetFormID(), a_via, curCharge, cfg.impactMinShield);
			return;
		}
		ResetRechargeClock(w);
		w.pending = 0.0f;
		w.bufferOpen = false;
		TriggerShieldDepletion(w, a, t, /*a_suppressExplosion=*/true);  // direct same-frame depletion (no 0.2s tick lag)
		SetAV(a, fx.charge, 0.0f);
		w.lastCharge = 0.0f;
		EvaluateShieldState(w, a, 0.0f);
		PlaceAtMe(a, fx.explosion, RE::NiPoint3(0.0f, 0.0f, 4.0f));
		TagBlast(a, t);
		REX::INFO("{:08X}: impact landing ({}{}): shield discharged", a->GetFormID(), a_via,
			a_drop > 0.0f ? std::format(", {:.0f} units", a_drop) : std::string());
	}

	void OnImpactLandEvent(RE::TESFormID a_actorID)
	{
		std::scoped_lock l{ g_lock };
		auto it = g_wearers.find(a_actorID);
		if (it == g_wearers.end() || !it->second.started) return;
		auto ref = it->second.handle.get();
		auto a = ref ? ref->As<RE::Actor>() : nullptr;
		if (!a || a->IsDead(false)) return;
		TriggerImpactWave(it->second, a, Now(), "ImpactLand");
	}

	template <std::size_t Which>
	struct AnimSinkHook
	{
		static RE::BSEventNotifyControl Thunk(RE::BSTEventSink<RE::BSAnimationGraphEvent>* a_this,
			const RE::BSAnimationGraphEvent& a_event, RE::BSTEventSource<RE::BSAnimationGraphEvent>* a_source)
		{
			static const RE::BSFixedString kImpactLand{ "ImpactLand" };
			if (g_wearerCount.load(std::memory_order_relaxed) != 0 && a_event.tag == kImpactLand) {
				const auto* ref = static_cast<const RE::TESObjectREFR*>(a_this);
				const auto id = ref->GetFormID();
				if (auto tasks = F4SE::GetTaskInterface()) {
					tasks->AddTask([id]() { OnImpactLandEvent(id); });
				}
			}
			return orig(a_this, a_event, a_source);
		}
		static inline REL::Relocation<decltype(Thunk)> orig;
	};

	template <std::size_t Which>
	bool SeatImpactLandVtable(const REL::ID& a_vtable, const char* a_name)
	{
		constexpr std::size_t kSlot = 1;  // BSTEventSink<BSAnimationGraphEvent>::ProcessEvent
		REL::Relocation<std::uintptr_t> vtbl{ a_vtable };
		AnimSinkHook<Which>::orig = vtbl.write_vfunc(kSlot, AnimSinkHook<Which>::Thunk);
		REX::INFO("impact wave: hooked {} ImpactLand sink", a_name);
		return true;
	}

	void ImpactTick(Wearer& w, RE::Actor* a, float t)
	{
		if (g_impactHookSeated.load(std::memory_order_relaxed)) return;  // real ImpactLand hook is active
		auto proc = a->currentProcess;
		auto mh = proc ? proc->middleHigh : nullptr;
		auto ctrl = mh ? mh->charController.get() : nullptr;
		if (!ctrl) return;
		const float fall = ctrl->fallTime;
		if (fall > 0.0f && w.lastFallTime <= 0.0f) w.fallStartZ = a->GetPositionZ();
		if (fall > 0.0f) w.fallStartZ = std::max(w.fallStartZ, a->GetPositionZ());
		const bool landed = w.lastFallTime > 0.0f && fall <= 0.0f;
		w.lastFallTime = fall;
		if (!landed || !w.powered || !RE::PowerArmor::ActorInPowerArmor(*a)) return;
		const float drop = w.fallStartZ - a->GetPositionZ();
		if (drop < cfg.impactMinFallHeight) return;
		TriggerImpactWave(w, a, t, "fall-fallback", drop);
	}

	// ------------------------------------------------------------------ piece glow (AEGISArtObjectVFXDelayScript)
	// Papyrus VisualEffect.Play / VisualEffect.Stop natives: exactly what the script did (the effect's own flags,
	// attach/rotation rules, and it follows the actor through 3D rebuilds and camera switches by itself).
	void PlayVFX(RE::BGSReferenceEffect* a_vfx, RE::Actor* a_target, RE::TESObjectREFR* a_ref = nullptr)
	{
		using func_t = void (*)(RE::BSScript::IVirtualMachine*, std::uint32_t, RE::BGSReferenceEffect*, RE::TESObjectREFR*, float, RE::TESObjectREFR*);
		static REL::Relocation<func_t> func{ REL::ID(2252256) };
		auto g = RE::GameVM::GetSingleton();
		auto vm = g ? g->GetVM().get() : nullptr;
		RE::TESObjectREFR* target = a_ref ? a_ref : a_target;
		if (vm && a_vfx && target) func(vm, 0, a_vfx, target, -1.0f, nullptr);
	}

	std::vector<RE::ReferenceEffect*> ModelEffectsOn(RE::TESObjectREFR* a_ref, RE::BGSReferenceEffect* a_vfx);
	void RetireFans(const std::vector<RE::ReferenceEffect*>& a_effects);

	void CullSubtree(RE::NiAVObject* a_obj)
	{
		if (!a_obj) return;
		a_obj->flags.flags |= 1ull;  // kAppCulled
		a_obj->SetLocalScale(0.0f);
		a_obj->SetWorldScale(0.0f);
		if (auto* node = a_obj->IsNode()) {
			for (auto& ch : node->children) {
				if (ch) CullSubtree(ch.get());
			}
		}
	}

	void StopVFX(RE::BGSReferenceEffect* a_vfx, RE::TESObjectREFR* a_target)  // stops every copy of it on the target instantly
	{
		if (a_vfx && a_target) {
			auto matched = ModelEffectsOn(a_target, a_vfx);
			REX::INFO("StopVFX: target={:08X} vfx={:08X} matched={}", a_target->GetFormID(), a_vfx->GetFormID(), matched.size());
			RetireFans(matched);
		}
		using func_t = void (*)(RE::BSScript::IVirtualMachine*, std::uint32_t, RE::BGSReferenceEffect*, RE::TESObjectREFR*);
		static REL::Relocation<func_t> func{ REL::ID(2252257) };
		auto g = RE::GameVM::GetSingleton();
		auto vm = g ? g->GetVM().get() : nullptr;
		if (vm && a_vfx && a_target) func(vm, 0, a_vfx, a_target);
	}

	// ------------------------------------------------------------------ piece glow (AEGISArtObjectVFXDelayScript)
	// One glow per running instance of the piece's magic effect: OnEffectStart -> wait -> Play, OnEffectFinish -> Stop.
	struct GlowState
	{
		const RE::ActiveEffect* instance{};  // the effect instance it belongs to (a re-equip makes a new one)
		std::uint16_t uid{ 0 };
		float startAt{ -1.0f };
		bool  playing{ false };
		bool  cleaned{ false };              // first sight since load: clear leftovers once before playing
	};
	std::unordered_map<std::uint64_t, GlowState> g_glow;  // (actor form ID << 32) | glow index

	const RE::ActiveEffect* RunningEffect(RE::Actor* a, RE::EffectSetting* a_mgef)
	{
		auto list = a->GetActiveEffectList();
		if (!list) return nullptr;
		for (auto& ae : list->data) {
			if (!ae || !ae->effect || ae->effect->effectSetting != a_mgef) continue;
			const auto flags = ae->flags.underlying();
			if (flags & ((1u << 15) | (1u << 18))) continue;  // inactive / dispelled
			return ae.get();
		}
		return nullptr;
	}

	void GlowTick(float t)
	{
		static const RE::BSFixedString kPlainTorso{ "X01_Torso:0" };
		static const RE::BSFixedString kTeslaTorsoGlow{ "X01_Torso_Tesla_GlowBlue:0" };
		std::unordered_set<std::uint64_t> seen;
		ForEachActor([&](RE::Actor* a) {
			if (a->IsDead(false)) return;
			for (std::size_t i = 0; i < fx.glows.size(); ++i) {
				auto& gd = fx.glows[i];
				if (!gd.vfx) continue;
				const RE::ActiveEffect* inst = RunningEffect(a, gd.effect);
				std::uint16_t uid = inst ? inst->uniqueID : 0u;
				// Pre-spawned / Quantum X-01 torsos use X01_Torso.nif without OMOD 0x214D (so MGEF 0x008B isn't running).
				// Detect X01_Torso:0 (without Tesla GlowBlue) on the worn 3D so the back fan spins on ALL X-01 suits!
				if (!inst && (gd.vfx->GetFormID() & 0xFFFFFF) == 0x2375) {
					if (auto* a3d = a->Get3D()) {
						if (auto* torsoNode = a3d->GetObjectByName(kPlainTorso)) {
							if (!a3d->GetObjectByName(kTeslaTorsoGlow)) {
								inst = reinterpret_cast<const RE::ActiveEffect*>(torsoNode);
								uid = 0xFFFFu;
							}
						}
					}
				}
				if (!inst) continue;
				const auto key = (static_cast<std::uint64_t>(a->GetFormID()) << 32) | i;
				seen.insert(key);
				auto& g = g_glow[key];
				if (g.instance != inst || g.uid != uid) {  // OnEffectStart (new instance)
					if (g.playing || !g.cleaned) {
						StopVFX(gd.vfx, a);  // the old instance's glow (OnEffectFinish) / leftovers from before a load
					}
					g.instance = inst;
					g.uid = uid;
					g.playing = false;
					g.cleaned = true;
					g.startAt = t + gd.wait;
				}
				if (!g.playing && g.startAt >= 0.0f && t >= g.startAt && a->Get3D()) {
					g.startAt = -1.0f;
					g.playing = true;
					PlayVFX(gd.vfx, a);
				}
			}
		});
		for (auto it = g_glow.begin(); it != g_glow.end();) {
			if (!seen.contains(it->first)) {  // OnEffectFinish: the piece came off
				const auto idx = static_cast<std::size_t>(it->first & 0xFFFFFFFF);
				auto ref = RE::TESForm::GetFormByID<RE::TESObjectREFR>(static_cast<RE::TESFormID>(it->first >> 32));
				if (it->second.playing && ref && idx < fx.glows.size()) {
					StopVFX(fx.glows[idx].vfx, ref);
				}
				it = g_glow.erase(it);
			} else {
				++it;
			}
		}
	}

	// ------------------------------------------------------------------ fan on parked frames
	// A frame showing an X01 fan torso (standard or Tesla) runs the torso's fan effect, as the armour does when worn.
	// It's the standard torso's effect for both, so the Tesla torso gets its fan but none of the lightning.
	// It goes by what the frame is drawing, not by who is using it: the fan keeps spinning while the armour opens for
	// ------------------------------------------------------------------ parked frame VFX (fan + all 6 Tesla pieces)
	// On a parked PA furniture, armor enchantments don't run; play each mounted piece's BGSReferenceEffect directly
	// based on its 3D node (X01_Torso_NoUpgrade:0, X01_Torso_Tesla:0, X01_Helmet_Tesla:0, X01_Arm*/Leg*_Tesla:0).
	// When the frame's 3D is rebuilt, start the new effect before retiring the old one so there is no gap.
	struct FrameFan
	{
		RE::ObjectRefHandle ref;
		std::vector<RE::NiAVObject*> nodes;
		std::vector<RE::NiAVObject*> pendingNodes;
		std::vector<float> playAt;
		std::vector<bool> cleaned;
	};
	std::unordered_map<RE::TESFormID, FrameFan> g_frameFans;  // every loaded power armour frame
	bool g_forceFrameScan{ true };

	bool IsPAFrame(RE::TESObjectREFR* a_ref)
	{
		auto base = a_ref ? a_ref->GetObjectReference() : nullptr;
		auto furn = base ? base->As<RE::TESFurniture>() : nullptr;
		return furn && fx.kwPAFurniture && furn->HasKeyword(fx.kwPAFurniture);
	}

	// Active ModelReferenceEffects matching a_vfx on a_ref. Checked against Fallout4.exe 1.11.240: vtable ID 833957,
	// art object at +0xB8, target handle +0x38, finished flag +0x40.
	std::vector<RE::ReferenceEffect*> ModelEffectsOn(RE::TESObjectREFR* a_ref, RE::BGSReferenceEffect* a_vfx)
	{
		static REL::Relocation<std::uintptr_t> modelVtbl{ REL::ID(833957) };
		std::vector<RE::ReferenceEffect*> out;
		auto lists = RE::ProcessLists::GetSingleton();
		auto art = a_vfx ? a_vfx->data.artObject : nullptr;
		if (!lists || !art || !a_ref) return out;
		RE::BSAutoLock l{ lists->magicEffectsLock };
		for (auto& e : lists->magicEffects) {
			auto te = e.get();
			if (!te || *reinterpret_cast<std::uintptr_t*>(te) != modelVtbl.address()) continue;
			auto r = static_cast<RE::ReferenceEffect*>(te);
			auto effectArt = *reinterpret_cast<RE::BGSArtObject**>(reinterpret_cast<std::uintptr_t>(te) + 0xB8);
			if (r->finished || effectArt != art) continue;
			if (r->target.get().get() != a_ref) continue;
			out.push_back(r);
		}
		return out;
	}

	void RetireFans(const std::vector<RE::ReferenceEffect*>& a_effects)
	{
		auto lists = RE::ProcessLists::GetSingleton();
		if (!lists || a_effects.empty()) return;
		std::vector<RE::NiPointer<RE::BSTempEffect>> toDetach;
		{
			RE::BSAutoLock l{ lists->magicEffectsLock };
			for (auto& e : lists->magicEffects) {  // only touch ones still in the list
				for (auto m : a_effects) {
					if (e.get() == m) {
						// Immediately hide the attached artObject3D (+0xC8 in 1.11.240) and its entire subtree
						if (auto* art3d = *reinterpret_cast<RE::NiAVObject**>(reinterpret_cast<std::uintptr_t>(m) + 0xC8)) {
							CullSubtree(art3d);
						}
						m->finished = true;
						toDetach.push_back(e);
					}
				}
			}
		}
		// Detach outside magicEffectsLock so lights & attached artObject3D vanish on the exact same frame
		for (auto& e : toDetach) {
			if (auto* r = static_cast<RE::ReferenceEffect*>(e.get())) {
				if (r->GetAttached()) {
					r->DetachImpl();
				}
			}
		}
	}

	bool IsBigArcNodeName(const char* a_name)
	{
		if (!a_name || !*a_name) return false;
		return std::strncmp(a_name, "LightningBolt_", 14) == 0 ||
			std::strncmp(a_name, "BoltGeo_", 8) == 0 ||
			std::strncmp(a_name, "Bolt_", 5) == 0;
	}

	// Hide only the big procedural lightning bolts on parked PA frames (keeps small LightningArcs_VFX, lights, fan, and pulse intact).
	void HideFrameBigArcs(RE::NiAVObject* a_obj)
	{
		if (!a_obj) return;
		if (IsBigArcNodeName(a_obj->name.c_str())) {
			a_obj->flags.flags |= 1ull;  // kAppCulled
			a_obj->SetLocalScale(0.0f);
			a_obj->SetWorldScale(0.0f);
			return;
		}
		if (auto* node = a_obj->IsNode()) {
			for (auto& child : node->children) {
				if (child) HideFrameBigArcs(child.get());
			}
		}
	}

	void UpdateFrameFan(FrameFan& f, RE::TESObjectREFR* a_ref, float t)
	{
		const std::size_t n = fx.frameVFX.size();
		if (f.nodes.size() != n) {
			f.nodes.assign(n, nullptr);
			f.pendingNodes.assign(n, nullptr);
			f.playAt.assign(n, -1.0f);
			f.cleaned.assign(n, false);
		}
		auto root = a_ref->Get3D();
		const bool alive = root && !a_ref->IsDisabled() && !a_ref->IsDeleted();
		int turnedOn = 0;
		bool anyActive = false;
		static const RE::BSFixedString kPlainTorso{ "X01_Torso:0" };
		static const RE::BSFixedString kTeslaTorsoGlow{ "X01_Torso_Tesla_GlowBlue:0" };
		for (std::size_t i = 0; i < n; ++i) {
			auto& slot = fx.frameVFX[i];
			RE::NiAVObject* node = alive ? root->GetObjectByName(slot.nodeName) : nullptr;
			// Pre-spawned / Quantum X-01 torsos use X01_Torso.nif (shape X01_Torso:0, no X01_Torso_NoUpgrade:0)
			if (!node && alive && i == 0 && !root->GetObjectByName(kTeslaTorsoGlow)) {
				node = root->GetObjectByName(kPlainTorso);
			}
			if (!node) {
				if (f.nodes[i]) {
					StopVFX(slot.vfx, a_ref);
					f.nodes[i] = nullptr;
				} else if (!f.cleaned[i]) {
					// Scrub any leftover/baked piece VFX (e.g. Tesla torso coils on a plain fan torso) on first sight
					if (!ModelEffectsOn(a_ref, slot.vfx).empty()) {
						StopVFX(slot.vfx, a_ref);
					}
					f.cleaned[i] = true;
				}
				f.pendingNodes[i] = nullptr;
				f.playAt[i] = -1.0f;
				continue;
			}
			anyActive = true;
			if (f.nodes[i] == node) continue;
			// Stagger piece VFX by slot.wait (0.2s steps) so all NiPointLights register cleanly with ShadowSceneNode
			if (f.pendingNodes[i] != node) {
				f.pendingNodes[i] = node;
				f.playAt[i] = t + slot.wait;
			}
			if (t < f.playAt[i]) continue;
			auto old = ModelEffectsOn(a_ref, slot.vfx);  // retire ONLY pre-existing copies (never races with new PlayVFX)
			PlayVFX(slot.vfx, nullptr, a_ref);
			RetireFans(old);
			if (!f.cleaned[i]) {
				f.cleaned[i] = true;
				++turnedOn;
			}
			f.nodes[i] = node;
			f.pendingNodes[i] = nullptr;
			f.playAt[i] = -1.0f;
		}
		if (alive && anyActive) {
			HideFrameBigArcs(root);
		}
		if (turnedOn > 0) {
			REX::INFO("frame {:08X}: {} piece VFX on", a_ref->GetFormID(), turnedOn);
		}
	}

	void FrameFanTick(bool a_discover, float t)
	{
		if (fx.frameVFX.empty() || !fx.kwPAFurniture) return;
		if (a_discover) {  // find loaded frames (cheap filter), forget unloaded ones
			std::unordered_set<RE::TESFormID> seen;
			if (auto tes = RE::TES::GetSingleton()) {
				tes->ForEachReference([&](RE::TESObjectREFR* a_ref) {
					if (IsPAFrame(a_ref) && a_ref->Get3D()) {
						seen.insert(a_ref->GetFormID());
						auto& f = g_frameFans[a_ref->GetFormID()];
						f.ref = a_ref->GetHandle();
					}
					return RE::BSContainer::ForEachResult::kContinue;
				});
			}
			for (auto it = g_frameFans.begin(); it != g_frameFans.end();) {
				if (!seen.contains(it->first)) {
					if (auto ref = it->second.ref.get()) {
						for (std::size_t i = 0; i < it->second.nodes.size() && i < fx.frameVFX.size(); ++i) {
							if (it->second.nodes[i]) StopVFX(fx.frameVFX[i].vfx, ref.get());
						}
					}
					it = g_frameFans.erase(it);
				} else {
					++it;
				}
			}
		}
		for (auto& [id, f] : g_frameFans) {
			auto ref = f.ref.get();
			if (ref) UpdateFrameFan(f, ref.get(), t);
		}
	}

	// ------------------------------------------------------------------ the hit hook
	bool IsMelee(const RE::HitData& a_hit)
	{
		using F = RE::HitData::Flag;
		const auto flags = a_hit.flags.underlying();
		if (flags & (static_cast<std::uint32_t>(F::kBash) | static_cast<std::uint32_t>(F::kTimedBash))) return true;
		auto weap = a_hit.weapon.object ? a_hit.weapon.object->As<RE::TESObjectWEAP>() : nullptr;
		return weap && ((fx.melee2H && weap->HasKeyword(fx.melee2H)) || (fx.melee1H && weap->HasKeyword(fx.melee1H)) ||
		                   (fx.unarmed && weap->HasKeyword(fx.unarmed)));
	}

	DoHitMe_t g_orig{ nullptr };

	void HookDoHitMe(RE::Actor* a_target, RE::HitData* a_hit)
	{
		if (a_hit && a_target && fx.charge) {
			std::scoped_lock l{ g_lock };
			auto it = g_wearers.find(a_target->GetFormID());
			if (it != g_wearers.end() && it->second.started && !a_target->IsDead(false)) {
				auto& w = it->second;
				// Friendly lightning cloak arc: cancel damage directly (replaces Papyrus OnHit heal-back)
				if (fx.arcSpell && a_hit->hitEffect == fx.arcSpell) {
					auto agg = a_hit->aggressor.get();
					auto aggActor = agg ? agg.get() : nullptr;
					if (!aggActor || aggActor->IsDead(false) || !aggActor->GetHostileToActor(a_target)) {
						a_hit->healthDamage = 0.0f;
						a_hit->totalDamage = 0.0f;
						a_hit->physicalDamage = 0.0f;
						a_hit->targetedLimbDamage = 0.0f;
						g_orig(a_target, a_hit);
						return;
					}
				}
				HitEvent e{ a_hit->healthDamage, cfg.meleeBypass && IsMelee(*a_hit), false, {} };
				if (auto agg = a_hit->aggressor.get()) e.aggressor = agg->GetHandle();
				const auto* loc = reinterpret_cast<const RE::NiPoint3A*>(&a_hit->impactData);
				if (loc && (loc->x != 0.0f || loc->y != 0.0f || loc->z != 0.0f)) {
					e.hitPos = RE::NiPoint3(loc->x, loc->y, loc->z);
					e.hasHitPos = true;
				}
				const float charge = Clamp(GetAV(a_target, fx.charge)) - w.pending;
				if (!e.melee && charge > 0.0f && w.powered && e.damage > 0.0f) {
					// the shield takes it: no health damage, no crippling, no crit
					a_hit->healthDamage = 0.0f;
					a_hit->totalDamage = 0.0f;
					a_hit->physicalDamage = 0.0f;
					a_hit->targetedLimbDamage = 0.0f;
					a_hit->criticalEffect = nullptr;
					using F = RE::HitData::Flag;
					auto flags = a_hit->flags.underlying();
					flags &= ~(static_cast<std::uint32_t>(F::kCritical) | static_cast<std::uint32_t>(F::kFatal) |
							   static_cast<std::uint32_t>(F::kDismemberLimb) | static_cast<std::uint32_t>(F::kExplodeLimb) |
							   static_cast<std::uint32_t>(F::kCrippleLimb));
					a_hit->flags = static_cast<F>(flags | static_cast<std::uint32_t>(F::kIgnoreCritical));
					e.absorbed = true;
				}
				w.hits.push_back(e);
			}
		}
		g_orig(a_target, a_hit);
	}

	bool HasShieldEffect(RE::Actor* a)
	{
		if (fx.shieldMaster) {
			if (auto list = a->GetActiveEffectList()) {
				for (auto& ae : list->data) {
					if (!ae || !ae->effect || ae->effect->effectSetting != fx.shieldMaster) continue;
					if (!(ae->flags.underlying() & (1u << 18))) return true;  // present & not dispelled (paused if pieces < 6)
				}
			}
		}
		return GetAV(a, fx.pieces) >= cfg.requiredPieces;
	}

	// ------------------------------------------------------------------ the frame task
	void Tick()
	{
		float dt = 0.0f;
		const float t = AdvanceSimTime(dt);
		if (InMenuMode()) return;
		std::scoped_lock l{ g_lock };
		// Discover/prune wearers at ~5 Hz (reusing a static set -> zero per-frame heap allocs; player checked every tick)
		static std::unordered_set<RE::TESFormID> s_current;
		static float s_nextWearerScan = 0.0f;
		const bool fullScan = g_forceFrameScan || (t >= s_nextWearerScan);
		if (fullScan) {
			s_nextWearerScan = t + 0.20f;
			s_current.clear();
			ForEachActor([&](RE::Actor* a) {
				if (cfg.playersOnly && a != RE::PlayerCharacter::GetSingleton()) return;
				if (a->IsDead(false)) return;
				if (!HasShieldEffect(a)) return;
				s_current.insert(a->GetFormID());
				auto& w = g_wearers[a->GetFormID()];
				if (!w.started) {
					w.handle = a->GetHandle();
					w.id = a->GetFormID();
					Start(w, a, t);
				}
			});
		} else if (auto* p = RE::PlayerCharacter::GetSingleton()) {
			if (!p->IsDead(false) && HasShieldEffect(p)) {
				auto& w = g_wearers[p->GetFormID()];
				if (!w.started) {
					w.handle = p->GetHandle();
					w.id = p->GetFormID();
					Start(w, p, t);
				}
			}
		}
		for (auto it = g_wearers.begin(); it != g_wearers.end();) {
			auto& w = it->second;
			auto ref = w.handle.get();
			auto a = ref ? ref->As<RE::Actor>() : nullptr;
			if (!a || a->IsDead(false) || (fullScan && !s_current.contains(it->first)) || (!fullScan && !HasShieldEffect(a))) {
				Finish(w, a);
				it = g_wearers.erase(it);
				continue;
			}
			for (auto snd : { &w.rechargeLoop, &w.lowLoop, &w.depletedLoop, &w.intensity, &w.active }) snd->Refollow(a);
			ProcessHits(w, a, t);
			if (w.bufferOpen && t >= w.bufferFlushAt) FlushBuffer(w, a, t);
			if (w.hitFlashOn && t >= w.hitFlashUntil) {
				RemoveSpell(a, fx.hit);
				w.hitFlashOn = false;
				w.hitFlashAlpha = 0.0f;
			}
			if (w.breakSpellUntil > 0.0f && t >= w.breakSpellUntil) {
				RemoveSpell(a, fx.breakSpell);
				w.breakSpellUntil = 0.0f;
			}
			if (w.rechargePulseUntil > 0.0f && t >= w.rechargePulseUntil) {
				RemoveSpell(a, fx.rechargeStart);
				w.rechargePulseUntil = 0.0f;
			}
			if (w.removePendingBand && w.pendingRemoveBand > 0) {
				const int rem = w.pendingRemoveBand;
				w.pendingRemoveBand = 0;
				w.removePendingBand = false;
				if (rem != w.vfxBand && fx.bandSpells[rem]) RemoveSpell(a, fx.bandSpells[rem]);
			}
			if (w.rechargeStartPending && t >= w.rechargeStartAt) {
				w.rechargeStartPending = false;
				StartRechargeProcess(w, a, t);
			}
			if (t >= w.nextTick) {
				w.nextTick = t + cfg.tickInterval;
				ShieldTick(w, a, t);
			}
			RechargeFrame(w, a, dt);
			if (cfg.cloak) {
				const bool inDanger = InDangerPhase(a);
				if (fx.arcSpell && t >= w.nextBolt) CloakTick(w, a, t, inDanger);
				AmbientArcTick(w, a, t, inDanger);
				BeamTick(w, a, t, inDanger);
			}
			if (cfg.impactWave) ImpactTick(w, a, t);
			++it;
		}
		g_wearerCount.store(static_cast<std::uint32_t>(g_wearers.size()), std::memory_order_relaxed);
		AnchoredBeamTick(t);
		GroundSparkTick(t);
		FPRechargeSweepTick(t);
		EnemyFlashTick(t);
		PulseTick(t);
		if (cfg.pieceGlow) {
			static float nextGlow = 0.0f;
			if (t >= nextGlow) {
				nextGlow = t + 0.05f;  // fast enough that the worn fan takes over from the frame's without a visible gap
				GlowTick(t);
			}
		}
		if (cfg.frameFan) {
			static float nextFan = 0.0f, nextScan = 0.0f;
			if (g_forceFrameScan || t >= nextFan) {  // immediate on load, then ~20x a second (new frames 2x/sec)
				nextFan = t + 0.05f;
				const bool scan = g_forceFrameScan || (t >= nextScan);
				g_forceFrameScan = false;
				if (scan) nextScan = t + 0.5f;
				FrameFanTick(scan, t);
			}
		}
	}

	// after a load every sound id and temp effect from before is meaningless: rebuild from the saved actor values
	void ResetAll()
	{
		std::scoped_lock l{ g_lock };
		for (auto& [id, w] : g_wearers) {
			for (auto s : { &w.rechargeLoop, &w.lowLoop, &w.depletedLoop, &w.intensity, &w.active }) s->Forget();
		}
		g_wearers.clear();
		g_wearerCount.store(0, std::memory_order_relaxed);
		g_glow.clear();
		g_frameFans.clear();
		g_forceFrameScan = true;
		g_pulses.clear();
		g_anchoredBeams.clear();
		g_groundSparks.clear();
		StopFPRechargeSweep();
		g_enemyFlashes.clear();
		g_tagged.clear();
		g_blastTagged.clear();
	}

	class Sinks : public RE::BSTEventSink<RE::TESDeathEvent>
	{
	public:
		static Sinks* Get()
		{
			static Sinks s;
			return &s;
		}
		RE::BSEventNotifyControl ProcessEvent(const RE::TESDeathEvent& a_event, RE::BSTEventSource<RE::TESDeathEvent>*) override
		{
			auto dead = a_event.actorDying ? a_event.actorDying->As<RE::Actor>() : nullptr;
			if (!a_event.dead || !dead) return RE::BSEventNotifyControl::kContinue;
			const auto id = dead->GetFormID();
			bool tagged;
			{
				std::scoped_lock l{ g_lock };
				tagged = g_tagged.erase(id) > 0;
				if (auto it = g_blastTagged.find(id); it != g_blastTagged.end()) {
					tagged = tagged || it->second >= Now();
					g_blastTagged.erase(it);
				}
			}
			if (tagged) {
				if (auto tasks = F4SE::GetTaskInterface()) {
					tasks->AddTask([id]() {
						if (auto a = RE::TESForm::GetFormByID<RE::Actor>(id)) {
							std::scoped_lock l{ g_lock };
							OnTaggedDeath(a);
						}
					});
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};

	bool g_ready = false;

	void OnMessage(F4SE::MessagingInterface::Message* a_msg)
	{
		switch (a_msg->type) {
		case F4SE::MessagingInterface::kGameDataReady:
			if (!a_msg->data || g_ready) break;
			if (!LoadForms()) {
				REX::WARN("{} records not found: plugin idle", kPlugin);
				break;
			}
			RE::TESDeathEvent::GetEventSource()->RegisterSink(Sinks::Get());
			if (SeatImpactLandVtable<0>(RE::VTABLE::Actor[3], "Actor") &&
			    SeatImpactLandVtable<1>(RE::VTABLE::PlayerCharacter[3], "PlayerCharacter")) {
				g_impactHookSeated.store(true, std::memory_order_relaxed);
			}
			SeatShaderUpdateHook();
			if (auto tasks = F4SE::GetTaskInterface()) {
				tasks->AddTaskPermanent([]() {
					if (g_ready) Tick();
				});
			}
			g_ready = true;
			REX::INFO("ready");
			break;
		case F4SE::MessagingInterface::kPreSaveGame:
			{
				std::scoped_lock l{ g_lock };
				for (auto& [id, w] : g_wearers) {
					DeleteMarker(w.src);
					DeleteMarker(w.chainSrc);
				}
				break;
			}
		case F4SE::MessagingInterface::kPreLoadGame:
		case F4SE::MessagingInterface::kPostLoadGame:
		case F4SE::MessagingInterface::kNewGame:
			ResetAll();
			break;
		default:
			break;
		}
	}
}

F4SE_PLUGIN_VERSION = []() noexcept {
	F4SE::PluginVersionData data{};
	data.PluginName("AegisShield");
	data.PluginVersion({ 1, 3, 0, 0 });
	data.AuthorName("Project Aegis");
	data.UsesAddressLibrary(true);
	data.IsLayoutDependent(true);
	return data;
}();

F4SE_PLUGIN_LOAD(const F4SE::LoadInterface* a_f4se)
{
	F4SE::Init(a_f4se, { .logName = "AegisShield", .trampoline = true, .trampolineSize = 64 });
	if (a_f4se->IsEditor()) return false;
	LoadSettings();
	auto messaging = F4SE::GetMessagingInterface();
	if (!messaging || !messaging->RegisterListener(OnMessage)) {
		REX::ERROR("could not register for F4SE messages");
		return false;
	}
	g_orig = InstallDoHitMeHook(HookDoHitMe);
	if (!g_orig) return false;
	REX::INFO("loaded");
	return true;
}
