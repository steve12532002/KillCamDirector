#include "PCH.h"
#include "Core.h"

#include "Settings.h"

#include <MinHook.h>
#include <nlohmann/json.hpp>

#include "TDM_API.h"

#ifdef GetObject
#	undef GetObject  // windows.h (UNICODE) renames it to GetObjectW
#endif

// Zan plays a killmove from the game's idle tree directly on the player and the enemy - the same request the
// game makes for its own killmoves (AIProcess::SetupSpecialIdle), so the enemy is pulled into the pair by the
// engine. What used to make that fail (found by reverse engineering 1.6.1170):
//  1. the idle's own conditions (random gates of killmove mods) - lifted for the one call;
//  2. the scene start's "does the enemy's body fit at the pair spot" collision check - skipped for Zan's
//     requests only (hook below). Everything else is the engine's normal path.

namespace Zan
{
	const char* SourceName(int a_source)
	{
		static const char* n[] = { "Vanilla & others", "Low-blow", "Thicc Thighs" };
		return a_source >= 0 && a_source < kSourceCount ? n[a_source] : "?";
	}

	namespace
	{
		std::string Lower(std::string a_s)
		{
			std::transform(a_s.begin(), a_s.end(), a_s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return a_s;
		}

		std::string EditorID(RE::TESForm* a_form)
		{
			const char* id = a_form ? a_form->GetFormEditorID() : nullptr;
			return id ? id : "";
		}

		void Notify(const char* a_msg)
		{
			using func_t = void (*)(const char*, const char*, bool);
			static REL::Relocation<func_t> func{ RELOCATION_ID(52050, 52933) };
			func(a_msg, nullptr, true);
		}

		bool InPair(RE::Actor* a_actor)
		{
			if (!a_actor) {
				return false;
			}
			if (a_actor->IsInKillMove()) {
				return true;
			}
			static const RE::BSFixedString kSynced("bIsSynced");
			bool v = false;
			return a_actor->GetGraphVariableBool(kSynced, v) && v;
		}

		bool IsCreatureText(const std::string& a_text)
		{
			static const char* words[] = { "bear", "wolf", "spider", "troll", "sabre", "sabrecat", "mammoth", "giant", "chaurus",
				"dragon", "werewolf", "vampirelord", "deathhound", "gargoyle", "horker", "riekling", "lurker", "netch", "boar",
				"husky", "dog", "horse", "skeever", "mudcrab", "atronach", "falmer", "draugr", "scrib", "ashhopper", "centurion",
				"spriggan", "hagraven", "creature", "dwarven", "sphere", "deer", "elk", "goat", "cow" };
			for (auto w : words) {
				if (a_text.find(w) != std::string::npos) {
					return true;
				}
			}
			return false;
		}

		bool IsHumanoid(RE::Actor* a_actor)
		{
			return a_actor && a_actor->HasKeywordString("ActorTypeNPC");
		}

		enum Weapon : unsigned
		{
			kW1H = 1 << 0,
			kW2H = 1 << 1,
			kWH2H = 1 << 2,
			kWDagger = 1 << 3,
		};

		unsigned PlayerWeapon(RE::Actor* a_player)
		{
			auto obj = a_player->GetEquippedObject(false);
			auto weap = obj ? obj->As<RE::TESObjectWEAP>() : nullptr;
			if (!weap) {
				return kWH2H;
			}
			using T = RE::WEAPON_TYPE;
			switch (weap->GetWeaponType()) {
			case T::kHandToHandMelee:
				return kWH2H;
			case T::kOneHandDagger:
				return kWDagger | kW1H;
			case T::kOneHandSword:
			case T::kOneHandAxe:
			case T::kOneHandMace:
				return kW1H;
			case T::kTwoHandSword:
			case T::kTwoHandAxe:
				return kW2H;
			default:
				return 0;
			}
		}

		// What an animation is FOR: the weapon in hand, the victim's race / sex / keywords, sneaking. Angles,
		// distance, chance and attack state don't matter for a direct play.
		bool Relevant(const RE::TESConditionItem* a_item, bool a_ignoreWeapon)
		{
			using F = RE::FUNCTION_DATA::FunctionID;
			switch (a_item->data.functionData.function.get()) {
			case F::kGetEquippedItemType:
				return !a_ignoreWeapon;
			case F::kGetIsRace:
			case F::kGetIsSex:
			case F::kHasKeyword:
			case F::kIsSneaking:
				return true;
			default:
				return false;
			}
		}

		// OR items bind to their neighbours, AND separates groups - the same rule the game uses
		bool Fits(RE::TESIdleForm* a_idle, RE::Actor* a_subject, RE::Actor* a_target, bool a_ignoreWeapon)
		{
			int guard = 0;
			for (auto i = a_idle; i && guard < 32; i = i->parentIdle, ++guard) {
				bool groupOk = false;
				bool groupHas = false;
				for (auto item = i->conditions.head; item; item = item->next) {
					bool ok = true;
					if (Relevant(item, a_ignoreWeapon)) {
						RE::ConditionCheckParams params(a_subject, a_target);
						ok = item->IsTrue(params);
					}
					groupOk = groupOk || ok;
					groupHas = true;
					if (!item->data.flags.isOR) {
						if (!groupOk) {
							return false;
						}
						groupOk = false;
						groupHas = false;
					}
				}
				if (groupHas && !groupOk) {
					return false;
				}
			}
			return true;
		}

		// ---- the room check bypass (1.6.1170: scene start ID 32792 +0x5B6 calls the character-controller
		// collision query that decides whether the enemy fits where the pair puts it)
		bool g_zanRequest = false;

		struct RoomCheck
		{
			static bool thunk(void* a_controller, float* a_pos, void* a_flags, bool a_arg)
			{
				bool r = func(a_controller, a_pos, a_flags, a_arg);
				return g_zanRequest ? true : r;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		bool InstallRoomBypass()
		{
			if (!REL::Module::IsAE() || REL::Module::get().version() != REL::Version(1, 6, 1170, 0)) {
				return false;
			}
			auto site = REL::ID(32792).address() + 0x5B6;
			if (*reinterpret_cast<std::uint8_t*>(site) != 0xE8) {
				return false;
			}
			RoomCheck::func = SKSE::GetTrampoline().write_call<5>(site, RoomCheck::thunk);
			return true;
		}

		using CamUpdateFn = void (*)(RE::PlayerCamera*);
		CamUpdateFn g_camUpdate = nullptr;

		// camera update: marker positions need this frame's camera
		void HookedCamUpdate(RE::PlayerCamera* a_this)
		{
			g_camUpdate(a_this);
			auto ui = RE::UI::GetSingleton();
			if (ui && ui->GameIsPaused()) {
				return;
			}
			Core::Get().UpdateMarkerScreen();
		}

		struct MainUpdateHook
		{
			static void thunk(RE::Main* a_this, float a_arg)
			{
				func(a_this, a_arg);
				auto player = RE::PlayerCharacter::GetSingleton();
				auto ui = RE::UI::GetSingleton();
				if (!player || !player->Is3DLoaded() || (ui && ui->GameIsPaused())) {
					return;
				}
				static REL::Relocation<float*> deltaTime{ RELOCATION_ID(523661, 410200) };
				Core::Get().Tick(player, std::clamp(*deltaTime, 0.0f, 0.1f));
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void Core::InstallHooks()
	{
		SKSE::AllocTrampoline(14 * 3);
		REL::Relocation<std::uintptr_t> mainUpdate{ RELOCATION_ID(35551, 36544), REL::VariantOffset(0x11F, 0x160, 0x0) };
		MainUpdateHook::func = SKSE::GetTrampoline().write_call<5>(mainUpdate.address(), MainUpdateHook::thunk);
		if (InstallRoomBypass()) {
			logger::info("Hooks installed (room check bypass for Zan's requests: on)");
		} else {
			logger::warn("Room check bypass needs Skyrim 1.6.1170 - not installed, more killmoves will be refused");
		}

		REL::Relocation<std::uintptr_t> cam{ RELOCATION_ID(49852, 50784) };
		MH_STATUS st = MH_Initialize();
		if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
			logger::error("MinHook init failed: no marker");
			return;
		}
		auto addr = reinterpret_cast<LPVOID>(cam.address());
		if (MH_CreateHook(addr, reinterpret_cast<LPVOID>(&HookedCamUpdate), reinterpret_cast<LPVOID*>(&g_camUpdate)) != MH_OK ||
			MH_EnableHook(addr) != MH_OK) {
			logger::error("Camera hook failed: no marker");
		}
	}

	// ---------------------------------------------------------------- finding the killmoves

	void Core::Build()
	{
		std::vector<RE::TESIdleForm*> idles;
		{
			auto [map, lock] = RE::TESForm::GetAllForms();
			RE::BSReadLockGuard guard{ lock.get() };
			if (map) {
				for (auto& [id, form] : *map) {
					if (form && form->GetFormType() == RE::FormType::Idle) {
						idles.push_back(static_cast<RE::TESIdleForm*>(form));
					}
				}
			}
		}

		for (auto idle : idles) {
			if (!idle->parentIdle) {
				continue;  // not in the idle tree: the engine refuses idles whose root it doesn't know
			}
			std::string ev = idle->animEventName.c_str() ? idle->animEventName.c_str() : "";
			std::string evl = Lower(ev);
			if (!evl.starts_with("pa_")) {
				continue;
			}
			std::string chain;
			int         guard = 0;
			for (auto i = idle; i && guard < 32; i = i->parentIdle, ++guard) {
				chain += Lower(EditorID(i)) + " ";
			}
			if (chain.find("killmove") == std::string::npos && evl.find("killmove") == std::string::npos) {
				continue;
			}
			// killmoves that need a horse, a sprint or a shield bash
			if ((chain.find("mount") != std::string::npos && chain.find("nonmount") == std::string::npos) ||
				chain.find("sprint") != std::string::npos || chain.find("bash") != std::string::npos) {
				continue;
			}
			Killmove km;
			km.idle = idle;
			km.event = ev;
			km.editorID = EditorID(idle);
			auto file = idle->GetFile(0);
			km.file = file ? std::string(file->GetFilename()) : "";
			auto fl = Lower(km.file);
			if (fl.find("lbk") != std::string::npos || fl.find("lowblow") != std::string::npos || fl.find("low-blow") != std::string::npos) {
				km.source = kLowBlow;
			} else if (fl.find("snusnu") != std::string::npos || fl.find("tttl") != std::string::npos || fl.find("thicc") != std::string::npos) {
				km.source = kThicc;
			}
			km.creature = IsCreatureText(evl + " " + chain);
			km.sneak = chain.find("sneak") != std::string::npos;
			_all.push_back(std::move(km));
		}

		ImportKaputt();
		LoadOffsets();

		// group the records by animation (one killmove mod registers the same animation many times)
		std::map<std::string, std::size_t> index;
		for (auto& km : _all) {
			auto [it, added] = index.try_emplace(km.event, _animations.size());
			if (added) {
				_animations.push_back(Animation{ km.event, km.source, km.creature, {} });
			}
			_animations[it->second].records.push_back(&km);
		}
		std::sort(_animations.begin(), _animations.end(), [](const Animation& a, const Animation& b) {
			return a.source != b.source ? a.source < b.source : a.event < b.event;
		});

		std::string       list = Settings::Get().blocked, item;
		std::stringstream ss(list);
		while (std::getline(ss, item, ',')) {
			if (!item.empty()) {
				_blocked.insert(item);
			}
		}

		int c[kSourceCount]{}, creatures = 0;
		for (auto& a : _animations) {
			c[a.source]++;
			creatures += a.creature;
		}
		logger::info("{} killmove animations ({} idle records): {} vanilla & others, {} Low-blow, {} Thicc Thighs; {} of them for creatures",
			_animations.size(), _all.size(), c[kVanilla], c[kLowBlow], c[kThicc], creatures);
	}

	// Killmove mods made for Kaputt (Low-blow's Pandora version, ...) have no idle records of their own - only
	// an animation list in Data/SKSE/Plugins/Kaputt/anims/*.json, and their animations are in the behaviour
	// files. Zan makes an idle for each one it does not know yet, hung under the same idle-tree node as a vanilla
	// killmove (the engine only plays idles whose tree it knows) but not listed there (the game never picks it).
	void Core::ImportKaputt()
	{
		namespace fs = std::filesystem;
		const fs::path dir = "Data/SKSE/Plugins/Kaputt/anims";
		std::error_code ec;
		if (!fs::is_directory(dir, ec)) {
			return;
		}
		Killmove* tplFront = nullptr;
		Killmove* tplSneak = nullptr;
		for (auto& km : _all) {
			if (km.source != kVanilla || km.creature || Lower(km.file) != "skyrim.esm" || !km.idle->parentIdle) {
				continue;
			}
			auto& t = km.sneak ? tplSneak : tplFront;
			if (!t) {
				t = &km;
			}
		}
		if (!tplFront) {
			logger::warn("Kaputt lists: no vanilla killmove to hang them under");
			return;
		}
		if (!tplSneak) {
			tplSneak = tplFront;
		}
		std::unordered_set<std::string> known;
		for (auto& km : _all) {
			known.insert(Lower(km.event));
		}
		auto factory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::TESIdleForm>();
		if (!factory) {
			return;
		}
		std::vector<Killmove> made;
		for (auto& entry : fs::directory_iterator(dir, ec)) {
			if (!entry.is_regular_file() || Lower(entry.path().extension().string()) != ".json") {
				continue;
			}
			auto file = entry.path().filename().string();
			auto fl = Lower(file);
			int  source = kVanilla;
			if (fl.find("lbk") != std::string::npos || fl.find("lowblow") != std::string::npos || fl.find("low-blow") != std::string::npos ||
				fl.find("low_blow") != std::string::npos) {
				source = kLowBlow;
			} else if (fl.find("snusnu") != std::string::npos || fl.find("tttl") != std::string::npos || fl.find("thicc") != std::string::npos) {
				source = kThicc;
			}
			nlohmann::json j;
			try {
				std::ifstream in(entry.path());
				j = nlohmann::json::parse(in);
			} catch (...) {
				logger::warn("Kaputt list {}: could not be read", file);
				continue;
			}
			if (!j.is_object()) {
				continue;
			}
			int added = 0;
			for (auto& [name, tagsJ] : j.items()) {
				if (!tagsJ.is_array()) {
					continue;
				}
				std::set<std::string> tags;
				for (auto& t : tagsJ) {
					if (t.is_string()) {
						tags.insert(Lower(t.get<std::string>()));
					}
				}
				// for a human attacker on a human victim
				bool attackerRace = false, attackerHuman = tags.contains("a_human");
				bool victimHuman = tags.contains("v_human") || tags.contains("v_female") || tags.contains("v_male");
				for (auto& t : tags) {
					if (t.starts_with("a_") && t != "a_human" && !t.starts_with("a_all") && t.find("1h") == std::string::npos &&
						t.find("2h") == std::string::npos && t.find("h2h") == std::string::npos && t.find("dagger") == std::string::npos &&
						t.find("unarmed") == std::string::npos) {
						attackerRace = true;  // a creature attacker (werewolf, vampire lord...)
					}
				}
				if ((attackerRace && !attackerHuman) || !victimHuman) {
					continue;
				}
				// Low-blow's list names six animations differently from the events its behaviour files register
				static const std::map<std::string, std::string> kAlias{
					{ "cbfrontgrab", "pa_frontgrab" },
					{ "cbstamphuman", "pa_fightcbstamp" },
					{ "cbkickandkill", "pa_Fightcb4kickandkill" },
					{ "cbbackstabnosneak", "pa_backstabnosneak" },
					{ "cbbackgrab", "pa_backgrab" },
					{ "cbbackgrabnosneak", "pa_backgrabnosneak" },
				};
				auto        alias = kAlias.find(Lower(name));
				std::string event = alias != kAlias.end() ? alias->second : "pa_" + name;
				if (!known.insert(Lower(event)).second) {
					continue;  // a plugin already has an idle for it
				}
				unsigned weapons = 0;
				bool     any = tags.contains("a_all") || tags.contains("a_all_r");
				for (auto& t : tags) {
					if (!t.starts_with("a_") || t.starts_with("a_all")) {
						continue;
					}
					if (t.find("h2h") != std::string::npos || t.find("unarmed") != std::string::npos) {
						weapons |= kWH2H;
					} else if (t.find("dagger") != std::string::npos) {
						weapons |= kWDagger;
					} else if (t.find("2h") != std::string::npos) {
						weapons |= kW2H;
					} else if (t.find("1h") != std::string::npos) {
						weapons |= kW1H;
					}
				}
				bool sneak = tags.contains("sneak");
				auto tpl = sneak ? tplSneak : tplFront;
				auto idle = factory->Create();
				if (!idle) {
					continue;
				}
				idle->data = tpl->idle->data;
				idle->conditions.head = nullptr;
				idle->childIdles = nullptr;
				idle->parentIdle = tpl->idle->parentIdle;
				idle->prevIdle = nullptr;
				idle->animFileName = tpl->idle->animFileName;
				idle->animEventName = event;
				Killmove km;
				km.idle = idle;
				km.event = event;
				km.editorID = "Zan_" + name;
				km.file = file;
				km.source = source;
				km.sneak = sneak;
				km.runtime = true;
				km.weapons = any ? 0 : weapons;
				made.push_back(std::move(km));
				++added;
			}
			logger::info("Kaputt list {}: {} killmoves added as {}", file, added, SourceName(source));
		}
		for (auto& km : made) {
			_all.push_back(std::move(km));
		}
	}

	void Core::Block(Killmove* a_km)
	{
		_hasKillmove.clear();
		if (!a_km || !_blocked.insert(a_km->editorID).second) {
			return;
		}
		auto& s = Settings::Get();
		s.blocked += (s.blocked.empty() ? "" : ",") + a_km->editorID;
		s.Save();
		logger::info("Blocked {} ({})", a_km->editorID, a_km->event);
	}

	void Core::ClearBlocked()
	{
		_hasKillmove.clear();
		_blocked.clear();
		Settings::Get().blocked.clear();
		Settings::Get().Save();
	}

	// ---------------------------------------------------------------- marks

	// The player is sneaking and this enemy has not noticed them
	bool Unseen(RE::PlayerCharacter* a_player, RE::Actor* a_actor)
	{
		return a_player->IsSneaking() && a_actor->RequestDetectionLevel(a_player) <= 0;
	}

	float HealthRatio(RE::Actor* a_actor)
	{
		auto avo = a_actor->AsActorValueOwner();
		if (!avo) {
			return 1.0f;
		}
		float cur = avo->GetActorValue(RE::ActorValue::kHealth);
		float max = avo->GetPermanentActorValue(RE::ActorValue::kHealth) +
		            a_actor->GetActorValueModifier(RE::ACTOR_VALUE_MODIFIER::kTemporary, RE::ActorValue::kHealth);
		return max > 0.0f ? cur / max : 1.0f;
	}

	bool Core::IsExecutable(RE::PlayerCharacter* a_player, RE::Actor* a_actor) const
	{
		auto& s = Settings::Get();
		if (!a_actor || a_actor == a_player || a_actor->IsDead() || !a_actor->Is3DLoaded() || a_actor->IsEssential() ||
			!a_actor->IsHostileToActor(a_player) || InPair(a_actor)) {
			return false;
		}
		if (!s.creatures && !IsHumanoid(a_actor)) {
			return false;
		}
		auto avo = a_actor->AsActorValueOwner();
		if (!avo) {
			return false;
		}
		float cur = avo->GetActorValue(RE::ActorValue::kHealth);
		float max = avo->GetPermanentActorValue(RE::ActorValue::kHealth) +
		            a_actor->GetActorValueModifier(RE::ACTOR_VALUE_MODIFIER::kTemporary, RE::ActorValue::kHealth);
		if (max <= 0.0f) {
			return false;
		}
		bool low = cur / max <= s.healthThreshold;
		return (low || (s.sneakExecute && Unseen(a_player, a_actor))) && a_actor->GetPosition().GetDistance(a_player->GetPosition()) < 3000.0f;
	}

	void Core::UpdateMarks(RE::PlayerCharacter* a_player)
	{
		if (auto pl = RE::ProcessLists::GetSingleton()) {
			pl->ForEachHighActor([&](RE::Actor* a) {
				if (IsExecutable(a_player, a) && HasKillmove(a_player, a)) {
					_marked[a->GetFormID()] = Mark{ a->GetHandle(), _clock, HealthRatio(a) > Settings::Get().healthThreshold };
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		// a marked enemy that heals (potion, regeneration) stays executable for 5 s
		for (auto it = _marked.begin(); it != _marked.end();) {
			auto a = it->second.handle.get();
			// an enemy marked only for being unaware: unmarked as soon as it notices the player
			bool keep = a && !a->IsDead() && !InPair(a.get()) && _clock - it->second.last < (it->second.stealth ? 0.25f : 5.0f);
			it = keep ? std::next(it) : _marked.erase(it);
		}
	}

	// The pair puts both actors where the animation wants them, in one frame. When that moved the player, cloth and
	// hair physics stretched across the distance. So the enemy is put there first: where the pair placed it the
	// last time this animation played (learned, kept in Zan_Offsets.ini), or a guess from its size the first time.
	// A killmove done from behind the enemy: as the pair placed it (the enemy facing the same way as the player),
	// or by its name before it has played once
	bool Core::IsBack(const Killmove& a_km) const
	{
		if (auto it = _offsets.find(Lower(a_km.event)); it != _offsets.end()) {
			float t = std::remainder(it->second.turn, 2.0f * RE::NI_PI);
			return std::abs(t) < 1.2f;
		}
		auto n = Lower(a_km.event + " " + a_km.editorID);
		return a_km.sneak || n.find("back") != std::string::npos || n.find("behind") != std::string::npos ||
		       n.find("bck") != std::string::npos || n.ends_with("_b");
	}

	bool Core::Place(RE::PlayerCharacter* a_player, RE::Actor* a_victim, const Killmove* a_km)
	{
		if (!Settings::Get().pullIn || !a_km) {
			return false;
		}
		Offset o;
		if (auto it = _offsets.find(Lower(a_km->event)); it != _offsets.end()) {
			o = it->second;  // both on one spot for Low-blow's: the enemy goes where the player stands
		} else if (a_km->runtime) {
			o.forward = 0.0f;  // Kaputt-made (Low-blow...): both actors share one spot
			o.turn = IsBack(*a_km) ? 0.0f : RE::NI_PI;
		} else {
			float radius = 0.0f;
			if (!IsHumanoid(a_victim)) {
				auto bmin = a_victim->GetBoundMin();
				auto bmax = a_victim->GetBoundMax();
				radius = std::max({ std::abs(bmin.x), std::abs(bmin.y), std::abs(bmax.x), std::abs(bmax.y) }) * a_victim->GetScale();
				radius = std::clamp(radius - 30.0f, 0.0f, 250.0f);
			}
			o.forward = 90.0f + radius;
			o.turn = RE::NI_PI;
		}
		auto  pp = _play.playerFrom;
		float h = a_player->GetHeading(false);
		float s = std::sin(h), c = std::cos(h);
		RE::NiPoint3 spot{ pp.x + s * o.forward + c * o.side, pp.y + c * o.forward - s * o.side, a_player->GetPositionZ() };
		if (a_victim->GetPosition().GetDistance(spot) > 5.0f) {
			a_victim->SetPosition(spot, true);
		}
		a_victim->SetHeading(h + o.turn);
		a_victim->Update3DPosition(true);  // body and animation graph follow now, not a frame later
		return true;
	}

	void Core::Learn(RE::PlayerCharacter* a_player, RE::Actor* a_victim, const Killmove* a_km)
	{
		auto  pp = a_player->GetPosition();
		auto  vp = a_victim->GetPosition();
		float h = a_player->GetHeading(false);
		float dx = vp.x - pp.x, dy = vp.y - pp.y;
		float s = std::sin(h), c = std::cos(h);
		Offset o;
		o.forward = dx * s + dy * c;
		o.side = dx * c - dy * s;
		o.turn = a_victim->GetHeading(false) - h;
		float moved = pp.GetDistance(_play.playerFrom);
		if (std::hypot(o.forward, o.side) > 400.0f) {
			return;  // not a believable pair placement
		}
		auto key = Lower(a_km->event);
		bool known = _offsets.contains(key);
		_offsets[key] = o;
		logger::info("    pair placement: enemy {:.0f} ahead, {:.0f} aside; you were moved {:.0f}{}", o.forward, o.side, moved,
			known ? "" : " (learned)");
		if (!known || moved > 10.0f) {
			SaveOffsets();
		}
	}

	void Core::LoadOffsets()
	{
		std::ifstream in("Data/SKSE/Plugins/Zan_Offsets.ini");
		std::string   line;
		while (std::getline(in, line)) {
			auto eq = line.find('=');
			if (eq == std::string::npos || line.starts_with(';')) {
				continue;
			}
			std::string key = line.substr(0, eq);
			while (!key.empty() && key.back() == ' ') {
				key.pop_back();
			}
			Offset o;
			if (std::sscanf(line.c_str() + eq + 1, " %f , %f , %f", &o.forward, &o.side, &o.turn) == 3) {
				_offsets[Lower(key)] = o;
			}
		}
		logger::info("{} learned pair placements", _offsets.size());
	}

	void Core::SaveOffsets() const
	{
		std::ofstream out("Data/SKSE/Plugins/Zan_Offsets.ini", std::ios::trunc);
		out << "; where each killmove's pair puts the enemy (ahead, aside, turn) - learned by Zan, safe to delete\n";
		for (auto& [k, o] : _offsets) {
			out << k << " = " << o.forward << ", " << o.side << ", " << o.turn << "\n";
		}
	}

	// Is there any killmove for this kind of enemy with the weapon in hand? (a giant frostbite spider has none:
	// it is not marked at all instead of the key doing nothing). Cached per race, weapon and sneaking.
	bool Core::HasKillmove(RE::PlayerCharacter* a_player, RE::Actor* a_victim)
	{
		auto race = a_victim->GetRace();
		auto obj = a_player->GetEquippedObject(false);
		std::uint64_t key = (static_cast<std::uint64_t>(race ? race->GetFormID() : 0) << 32) ^
		                    (static_cast<std::uint64_t>(obj ? obj->GetFormID() : 0) << 2) ^ (a_player->IsSneaking() ? 1u : 0u) ^
		                    (Unseen(a_player, a_victim) ? 2u : 0u);
		if (auto it = _hasKillmove.find(key); it != _hasKillmove.end()) {
			return it->second;
		}
		_quiet = true;
		bool any = !Order(a_player, a_victim, {}).empty();
		_quiet = false;
		_hasKillmove[key] = any;
		return any;
	}

	// The marked enemy in front within reach; otherwise the nearest marked one around (wounded enemies back off
	// and circle) within twice the reach - the pair pulls it in.
	RE::Actor* Core::PickVictim(RE::PlayerCharacter* a_player, bool& a_tooFar)
	{
		auto&      s = Settings::Get();
		RE::Actor* best = nullptr;
		float      bestD = s.range;
		RE::Actor* around = nullptr;
		float      aroundD = s.range * 2.0f;
		a_tooFar = false;
		for (auto& [id, m] : _marked) {
			auto a = m.handle.get();
			if (!a || a->IsDead() || InPair(a.get())) {
				continue;
			}
			float d = a->GetPosition().GetDistance(a_player->GetPosition());
			float ang = std::abs(a_player->GetHeadingAngle(a->GetPosition(), true));
			float dz = std::abs(a->GetPositionZ() - a_player->GetPositionZ());
			if (dz > 80.0f) {
				continue;
			}
			if (d <= bestD && ang <= s.cone) {
				bestD = d;
				best = a.get();
			}
			if (d <= aroundD) {
				aroundD = d;
				around = a.get();
			}
			a_tooFar = true;
		}
		return best ? best : around;
	}

	RE::Actor* Core::NearestEnemy(RE::PlayerCharacter* a_player)
	{
		RE::Actor* best = nullptr;
		float      bestD = 400.0f;
		if (auto pl = RE::ProcessLists::GetSingleton()) {
			pl->ForEachHighActor([&](RE::Actor* a) {
				if (a && !a->IsDead() && a != a_player && a->Is3DLoaded() && !InPair(a) && a->IsHostileToActor(a_player)) {
					float d = a->GetPosition().GetDistance(a_player->GetPosition());
					if (d < bestD) {
						bestD = d;
						best = a;
					}
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		return best;
	}

	void Core::UpdateMarkerScreen()
	{
		std::vector<MarkerDraw> out;
		auto&                   s = Settings::Get();
		auto                    cam = RE::Main::WorldRootCamera();
		auto                    player = RE::PlayerCharacter::GetSingleton();
		if (s.enabled && s.markerEnabled && cam && player) {
			static const RE::BSFixedString kHead("NPC Head [Head]");
			auto&                          rt = cam->GetRuntimeData();
			auto&                          rt2 = cam->GetRuntimeData2();
			for (auto& [id, m] : _marked) {
				auto a = m.handle.get();
				if (!a) {
					continue;
				}
				RE::NiPoint3 p = a->GetPosition();
				p.z += a->GetHeight();
				if (auto root = a->Get3D(false)) {
					if (auto head = root->GetObjectByName(kHead)) {
						p = head->world.translate;
					}
				}
				p.z += s.markerHeight;
				float x = 0, y = 0, z = 0;
				RE::NiCamera::WorldPtToScreenPt3(rt.worldToCam, rt2.port, p, x, y, z, 1e-5f);
				RE::NiPoint3 fwd = player->GetPosition() - cam->world.translate;
				RE::NiPoint3 to = p - cam->world.translate;
				fwd.z = to.z = 0.0f;
				bool front = fwd.Length() < 1.0f || fwd.Dot(to) > 0.0f;
				if (front && x > -0.1f && x < 1.1f && y > -0.1f && y < 1.1f) {
					out.push_back({ x, 1.0f - y });
				}
			}
		}
		std::scoped_lock l(_markerLock);
		_markers = std::move(out);
	}

	// ---------------------------------------------------------------- choosing

	std::string Core::WeaponCategory()
	{
		auto player = RE::PlayerCharacter::GetSingleton();
		auto obj = player ? player->GetEquippedObject(false) : nullptr;
		auto weap = obj ? obj->As<RE::TESObjectWEAP>() : nullptr;
		if (!weap) {
			return "Unarmed";
		}
		// a keyword the player made a custom list for wins; otherwise the standard weapon-type keyword
		for (auto& [cat, set] : Settings::Get().custom) {
			if (!set.empty() && cat != "Unarmed" && weap->HasKeywordString(cat)) {
				return cat;
			}
		}
		static const char* standard[] = { "WeapTypeSword", "WeapTypeGreatsword", "WeapTypeWarAxe", "WeapTypeBattleaxe",
			"WeapTypeMace", "WeapTypeWarhammer", "WeapTypeDagger", "WeapTypeBow", "WeapTypeStaff" };
		for (auto k : standard) {
			if (weap->HasKeywordString(k)) {
				return k;
			}
		}
		return "Unarmed";
	}

	// What to try, one record per animation, in order: a source drawn by the weights, then an animation from it
	// (recently played ones last), and so on until all are listed.
	std::vector<Killmove*> Core::Order(RE::PlayerCharacter* a_player, RE::Actor* a_victim, const std::string& a_only)
	{
		auto& s = Settings::Get();
		bool  humanoid = IsHumanoid(a_victim);
		bool  sneaking = a_player->IsSneaking();

		// the custom list for the weapon in hand (humanoid victims only)
		const std::set<std::string>* custom = nullptr;
		std::string                  category;
		if (a_only.empty() && humanoid) {
			category = WeaponCategory();
			auto it = s.custom.find(category);
			if (it != s.custom.end() && !it->second.empty()) {
				custom = &it->second;
			}
		}
		bool chosen = custom != nullptr || !a_only.empty();
		// sneaking up unseen: sneak killmoves only (the normal ones too only if the enemy is down to the threshold
		// and no sneak killmove fits)
		const bool stealth = s.sneakExecute && !_ignoreStealth && a_only.empty() && Unseen(a_player, a_victim);

		// Which side of the enemy the player is on: a killmove for the other side teleported the player round it
		// (facing it and a from-behind animation came up, the player jumped behind it). Those for the other side
		// are only used when none for this side fits.
		const bool behind = std::abs(a_victim->GetHeadingAngle(a_player->GetPosition(), false)) > 110.0f;
		std::map<std::string, std::vector<Killmove*>> bySource[kSourceCount];
		std::map<std::string, std::vector<Killmove*>> otherSide[kSourceCount];
		for (auto& km : _all) {
			if (!a_only.empty() && km.event != a_only) {
				continue;
			}
			if (_blocked.contains(km.editorID) || _sessionBlocked.contains(km.editorID)) {
				continue;
			}
			if (km.creature == humanoid) {
				continue;  // human killmoves for humans, creature killmoves for creatures
			}
			if (km.sneak && !sneaking) {
				continue;
			}
			if (stealth && !km.sneak) {
				continue;
			}
			if (custom && !custom->contains(km.event)) {
				continue;
			}
			// a chosen animation (custom list / test) may be played with any weapon
			if (km.runtime) {
				if (!chosen && km.weapons && !(km.weapons & PlayerWeapon(a_player))) {
					continue;
				}
			} else if (!Fits(km.idle, a_player, a_victim, chosen)) {
				continue;
			}
			if (!chosen && IsBack(km) != behind) {
				otherSide[km.source][km.event].push_back(&km);
				continue;
			}
			bySource[km.source][km.event].push_back(&km);
		}
		if (std::all_of(std::begin(bySource), std::end(bySource), [](auto& m) { return m.empty(); })) {
			for (int i = 0; i < kSourceCount; ++i) {
				bySource[i] = std::move(otherSide[i]);
			}
		}

		if (stealth && std::all_of(std::begin(bySource), std::end(bySource), [](auto& m) { return m.empty(); })) {
			if (HealthRatio(a_victim) > s.healthThreshold) {
				return {};
			}
			_ignoreStealth = true;
			auto plain = Order(a_player, a_victim, a_only);
			_ignoreStealth = false;
			return plain;
		}
		if (stealth && !_quiet) {
			logger::info("  unseen: sneak killmoves only");
		}

		const int              weights[kSourceCount] = { s.weightVanilla, s.weightLowBlow, s.weightThicc };
		std::vector<Killmove*> order;
		std::size_t            total = 0;
		for (auto& m : bySource) {
			total += m.size();
		}
		for (;;) {
			std::vector<int> src, w;
			for (int i = 0; i < kSourceCount; ++i) {
				int weight = chosen ? 1 : weights[i];  // a custom list / test plays what was chosen
				if (!bySource[i].empty() && weight > 0) {
					src.push_back(i);
					w.push_back(weight);
				}
			}
			if (src.empty()) {
				break;
			}
			std::discrete_distribution<int> pickSource(w.begin(), w.end());
			auto&                           events = bySource[src[pickSource(_rng)]];
			std::vector<std::string>        names, fresh;
			for (auto& [ev, recs] : events) {
				names.push_back(ev);
				if (std::find(_recent.begin(), _recent.end(), ev) == _recent.end()) {
					fresh.push_back(ev);
				}
			}
			auto&                                      from = fresh.empty() ? names : fresh;
			std::uniform_int_distribution<std::size_t> pickEv(0, from.size() - 1);
			std::string                                ev = from[pickEv(_rng)];
			auto&                                      recs = events[ev];
			std::uniform_int_distribution<std::size_t> pickRec(0, recs.size() - 1);
			order.push_back(recs[pickRec(_rng)]);
			events.erase(ev);
		}
		if (!_quiet) {
			logger::info("  {} animations fit{}", total, custom ? " (custom list " + category + ")" : "");
		}
		return order;
	}

	// ---------------------------------------------------------------- playing

	// True Directional Movement's target lock: released for the execution (its camera and turning fought the pair),
	// and kept off until the execution is over
	namespace
	{
		TDM_API::IVTDM5* g_tdm = nullptr;
		bool             g_tdmAsked = false;
		bool             g_tdmHeld = false;

		TDM_API::IVTDM5* TDM()
		{
			if (!g_tdmAsked) {
				g_tdmAsked = true;
				g_tdm = static_cast<TDM_API::IVTDM5*>(TDM_API::RequestPluginAPI(TDM_API::InterfaceVersion::V5));
				logger::info("True Directional Movement: {}", g_tdm ? "found (its target lock is released for executions)" : "not installed");
			}
			return g_tdm;
		}
	}

	void Core::HoldTargetLock(bool a_hold)
	{
		auto tdm = TDM();
		if (!tdm) {
			return;
		}
		if (a_hold && !g_tdmHeld && tdm->GetTargetLockState()) {
			auto r = tdm->RequestDisableTargetLock(SKSE::GetPluginHandle());
			g_tdmHeld = r == TDM_API::APIResult::OK || r == TDM_API::APIResult::AlreadyGiven;
			logger::info("  target lock released{}", g_tdmHeld ? "" : std::format(" - refused by TDM ({})", static_cast<int>(r)));
		} else if (!a_hold && g_tdmHeld) {
			tdm->ReleaseDisableTargetLock(SKSE::GetPluginHandle());
			g_tdmHeld = false;
		}
	}

	void Core::Start(RE::PlayerCharacter* a_player, RE::Actor* a_victim, const std::string& a_only)
	{
		auto order = Order(a_player, a_victim, a_only);
		if (order.empty()) {
			_lastResult = "no animation fits";
			Notify("\xE6\xB2\x92\xE6\x9C\x89\xE5\x8F\xAF\xE7\x94\xA8\xE7\x9A\x84\xE8\x99\x95\xE6\xB1\xBA\xE5\x8B\x95\xE4\xBD\x9C");  // 沒有可用的處決動作
			return;
		}
		HoldTargetLock(true);
		_play = Play{};
		_play.active = true;
		_play.victim = a_victim->GetHandle();
		_play.order = std::move(order);
		_play.playerFrom = a_player->GetPosition();
		TryStart(a_player, a_victim);  // usually accepted at once; PlayTick keeps trying briefly otherwise
	}

	bool Core::TryStart(RE::PlayerCharacter* a_player, RE::Actor* a_victim)
	{
		auto process = a_player->GetActorRuntimeData().currentProcess;
		if (!process || _play.index >= _play.order.size()) {
			return false;
		}
		auto km = _play.order[_play.index];

		// The enemy is put where the pair wants it (moved and turned at once, Update3DPosition) and the pair is
		// asked for in the same frame - waiting let the enemy's AI move it off again.
		// every try, not once: while the game refuses, the enemy's AI walks it off its spot again
		Place(a_player, a_victim, _play.order[_play.index]);
		_play.placed = _play.index;

		// both sides free: no attack, stagger or block running into the pair
		static const RE::BSFixedString kAttackStop("attackStop");
		static const RE::BSFixedString kStaggerStop("staggerStop");
		static const RE::BSFixedString kBlockStop("blockStop");
		a_player->NotifyAnimationGraph(kAttackStop);
		a_victim->NotifyAnimationGraph(kAttackStop);
		a_victim->NotifyAnimationGraph(kStaggerStop);
		a_victim->NotifyAnimationGraph(kBlockStop);
		static const RE::BSFixedString kGetUpEnd("GetUpEnd");
		if (auto st = a_victim->AsActorState();
			st && (st->GetKnockState() == RE::KNOCK_STATE_ENUM::kGetUp || st->GetKnockState() == RE::KNOCK_STATE_ENUM::kQueued)) {
			st->actorState1.knockState = RE::KNOCK_STATE_ENUM::kNormal;
			a_victim->NotifyAnimationGraph(kGetUpEnd);
		}
		// The player is NOT turned: an instant turn (and the jump into place) whipped cloth/hair physics and
		// motion blur across the screen. The enemy faces the player instead and the pair places it in front.
		if (!Settings::Get().pullIn) {  // otherwise Place() turned it the way the animation wants
			auto pp = a_player->GetPosition();
			auto vp = a_victim->GetPosition();
			a_victim->SetHeading(std::atan2(pp.x - vp.x, pp.y - vp.y));
		}

		// for this one call the idle and its parents carry no conditions (their random gates would refuse it;
		// what the animation is for was checked by Order)
		std::vector<std::pair<RE::TESIdleForm*, RE::TESConditionItem*>> heads;
		int                                                             guard = 0;
		for (auto n = km->idle; n && guard < 32; n = n->parentIdle, ++guard) {
			heads.emplace_back(n, n->conditions.head);
			n->conditions.head = nullptr;
		}
		g_zanRequest = true;
		bool ok = process->SetupSpecialIdle(a_player, RE::DEFAULT_OBJECT::kActionIdle, km->idle, true, false, a_victim);
		g_zanRequest = false;
		for (auto& [n, h] : heads) {
			n->conditions.head = h;
		}
		if (!ok) {
			_play.refusals++;
			return false;
		}
		logger::info("  play {} - {} ({}){}", SourceName(km->source), km->event, km->editorID,
			_play.refusals ? std::format(" after {} refusals", _play.refusals) : std::string());
		// refused for a whole turn while this one was taken at once: the refusal was the animation's own.
		// Three times like that and it is left out until the game restarts.
		for (auto r : _play.refused) {
			if (r == km) {
				continue;
			}
			int n = ++_strikes[r->editorID];
			logger::info("    {} ({}) was refused ({}x)", r->event, r->editorID, n);
			if (n >= 3) {
				_sessionBlocked.insert(r->editorID);
				_hasKillmove.clear();
				logger::info("    {} left out until the game restarts", r->editorID);
			}
		}
		_play.trying = false;
		_play.km = km;
		_play.timer = 0.0f;
		_lastPlayed = km;
		_lastResult = std::string(SourceName(km->source)) + ": " + km->event + " [" + km->editorID + "]";
		return true;
	}

	namespace
	{
		// Only an edge cuts: swords, daggers, axes, greatswords, battleaxes (not maces, warhammers, fists)
		bool HasBlade(RE::Actor* a_actor)
		{
			auto obj = a_actor->GetEquippedObject(false);
			auto weap = obj ? obj->As<RE::TESObjectWEAP>() : nullptr;
			if (!weap) {
				return false;
			}
			using T = RE::WEAPON_TYPE;
			switch (weap->GetWeaponType()) {
			case T::kOneHandSword:
			case T::kOneHandDagger:
			case T::kOneHandAxe:
			case T::kTwoHandSword:
				return true;
			case T::kTwoHandAxe:
				return !weap->HasKeywordString("WeapTypeWarhammer");
			default:
				return false;
			}
		}

		float Dot(const RE::NiPoint3& a, const RE::NiPoint3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

		// The closest points of the segments p0-p1 and q0-q1: their distance, and where on q (0..1)
		float SegmentDistance(const RE::NiPoint3& p0, const RE::NiPoint3& p1, const RE::NiPoint3& q0, const RE::NiPoint3& q1, float& a_onQ)
		{
			auto  d1 = p1 - p0, d2 = q1 - q0, r = p0 - q0;
			float a = Dot(d1, d1), e = Dot(d2, d2), f = Dot(d2, r);
			float s = 0.0f, t = 0.0f;
			if (a < 1e-6f && e < 1e-6f) {
				a_onQ = 0.0f;
				return r.Length();
			}
			if (a < 1e-6f) {
				t = std::clamp(f / e, 0.0f, 1.0f);
			} else {
				float c = Dot(d1, r);
				if (e < 1e-6f) {
					s = std::clamp(-c / a, 0.0f, 1.0f);
				} else {
					float b = Dot(d1, d2), den = a * e - b * b;
					s = den > 1e-6f ? std::clamp((b * f - c * e) / den, 0.0f, 1.0f) : 0.0f;
					t = (b * s + f) / e;
					if (t < 0.0f) {
						t = 0.0f;
						s = std::clamp(-c / a, 0.0f, 1.0f);
					} else if (t > 1.0f) {
						t = 1.0f;
						s = std::clamp((b - c) / a, 0.0f, 1.0f);
					}
				}
			}
			a_onQ = t;
			return ((p0 + d1 * s) - (q0 + d2 * t)).Length();
		}

		// What the blade test saw over one killmove, for the log
		struct BladeSeen
		{
			std::string how;                 // how the blade was found
			float       length{ 0.0f };
			float       closest[6]{ 1e9f, 1e9f, 1e9f, 1e9f, 1e9f, 1e9f };  // nearest the blade came to each limb
			int         missingBones{ 0 };
		};
		BladeSeen g_seen;

		// Where the player's blade goes through the victim right now: the limb (1..4, 5 the neck) and how far along it,
		// or 0 when the blade is nowhere in a limb or the neck (a thrust to the chest cuts nothing off)
		int BladeContact(RE::Actor* a_player, RE::Actor* a_victim, float& a_along)
		{
			auto p3d = a_player->Get3D(false);
			auto v3d = a_victim->Get3D(false);
			auto hand = p3d ? p3d->GetObjectByName("WEAPON") : nullptr;
			if (!v3d || !hand) {
				g_seen.how = !v3d ? "no enemy model" : "no WEAPON node";
				return 0;
			}
			// the blade: from the hand to the far side of the weapon model's bounds; if those are not there, along the
			// weapon node's length axis as long as such a weapon is
			auto hilt = hand->world.translate;
			RE::NiPoint3 tip;
			auto handNode = hand->AsNode();
			RE::NiAVObject* model = handNode && !handNode->GetChildren().empty() ? handNode->GetChildren()[0].get() : nullptr;
			auto toCenter = model ? model->worldBound.center - hilt : RE::NiPoint3{};
			if (model && model->worldBound.radius > 5.0f && toCenter.Length() > 3.0f) {
				auto dir = toCenter;
				dir.Unitize();
				tip = hilt + dir * (toCenter.Length() + model->worldBound.radius);
				g_seen.how = "model bounds";
			} else {
				auto obj = a_player->GetEquippedObject(false);
				auto weap = obj ? obj->As<RE::TESObjectWEAP>() : nullptr;
				float len = !weap ? 50.0f : weap->IsTwoHandedSword() || weap->IsTwoHandedAxe() ? 95.0f : weap->IsOneHandedDagger() ? 30.0f : 70.0f;
				RE::NiPoint3 axis{ hand->world.rotate.entry[0][1], hand->world.rotate.entry[1][1], hand->world.rotate.entry[2][1] };
				tip = hilt + axis * len;
				g_seen.how = "node axis";
			}
			g_seen.length = (tip - hilt).Length();
			struct Limb
			{
				int         id;
				const char* bones[3];
				float       reach;  // how close the blade must come: the limb's thickness and then some
			};
			static constexpr Limb kLimbs[]{
				{ 1, { "NPC R UpperArm [RUar]", "NPC R Forearm [RLar]", "NPC R Hand [RHnd]" }, 14.0f },
				{ 2, { "NPC L UpperArm [LUar]", "NPC L Forearm [LLar]", "NPC L Hand [LHnd]" }, 14.0f },
				{ 3, { "NPC R Thigh [RThg]", "NPC R Calf [RClf]", "NPC R Foot [Rft ]" }, 17.0f },
				{ 4, { "NPC L Thigh [LThg]", "NPC L Calf [LClf]", "NPC L Foot [Lft ]" }, 17.0f },
				{ 5, { "NPC Neck [Neck]", "NPC Head [Head]", nullptr }, 13.0f },
			};
			int   best = 0;
			float bestD = 1e9f;
			for (auto& l : kLimbs) {
				RE::NiPoint3 pts[3];
				int          n = 0;
				for (auto name : l.bones) {
					auto b = name ? v3d->GetObjectByName(name) : nullptr;
					if (!b) {
						break;
					}
					pts[n++] = b->world.translate;
				}
				if (n < 2) {
					g_seen.missingBones++;
					continue;
				}
				float total = 0.0f;
				for (int i = 0; i + 1 < n; ++i) {
					total += (pts[i + 1] - pts[i]).Length();
				}
				float run = 0.0f;
				for (int i = 0; i + 1 < n; ++i) {
					float t = 0.0f;
					float d = SegmentDistance(hilt, tip, pts[i], pts[i + 1], t);
					float seg = (pts[i + 1] - pts[i]).Length();
					g_seen.closest[l.id] = std::min(g_seen.closest[l.id], d);
					if (d < l.reach && d < bestD) {
						bestD = d;
						best = l.id;
						a_along = total > 0.0f ? std::clamp((run + seg * t) / total, 0.1f, 0.95f) : 0.5f;
					}
					run += seg;
				}
			}
			return best;
		}

		std::atomic<int> g_cutAnswer{ 0 };  // 0 waiting, 1 taken, 2 refused

		// Every cut Flesh and Steel makes (its mod event FAS_Dismembered): a victim its own rules already cut, from the
		// killmove's blows, is not ordered a second cut
		std::mutex                      g_cutLock;
		std::unordered_set<RE::FormID>  g_cutBodies;

		class CutWatcher : public RE::BSTEventSink<SKSE::ModCallbackEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const SKSE::ModCallbackEvent* a_event, RE::BSTEventSource<SKSE::ModCallbackEvent>*) override
			{
				if (a_event && a_event->eventName == "FAS_Dismembered" && a_event->sender) {
					std::scoped_lock l(g_cutLock);
					g_cutBodies.insert(a_event->sender->GetFormID());
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		bool WasCut(RE::FormID a_body)
		{
			std::scoped_lock l(g_cutLock);
			return g_cutBodies.contains(a_body);
		}

		class CutAnswer : public RE::BSScript::IStackCallbackFunctor
		{
		public:
			void operator()(RE::BSScript::Variable a_result) override { g_cutAnswer = a_result.IsBool() && a_result.GetBool() ? 1 : 2; }
			void SetObject(const RE::BSTSmartPointer<RE::BSScript::Object>&) override {}
		};
	}

	void Core::PlayTick(RE::PlayerCharacter* a_player, float a_dt)
	{
		auto victim = _play.victim.get();
		if (_play.trying) {
			if (!victim || victim->IsDead()) {
				_play = Play{};
				return;
			}
			// the game refuses now and then for a frame (the pair's sync not ready): try again every frame,
			// a new animation every 0.3 s, give up after 1.5 s
			_play.tryTime += a_dt;
			if (_play.tryTime > 1.5f) {
				logger::info("  refused for 1.5 s ({} tries)", _play.refusals);
				_lastResult = "refused";
				Notify("\xE8\x99\x95\xE6\xB1\xBA\xE5\x8B\x95\xE7\x95\xAB\xE5\x95\x9F\xE5\x8B\x95\xE5\xA4\xB1\xE6\x95\x97");  // 處決動畫啟動失敗
				_play = Play{};
				return;
			}
			auto next = static_cast<std::size_t>(_play.tryTime / 0.3f) % _play.order.size();
			if (next != _play.index) {
				_play.refused.insert(_play.order[_play.index]);
			}
			_play.index = next;
			TryStart(a_player, victim.get());
			return;
		}

		_play.timer += a_dt;
		bool pIn = InPair(a_player);
		bool vIn = victim && InPair(victim.get());
		if (pIn && !_play.playerIn) {
			_play.playerIn = true;
			logger::info("    you in the pair after {:.2f}s", _play.timer);
		}
		// while the pair plays: where the blade goes through the victim (the latest place counts: the killing blow)
		if (_cut && victim && _play.victimIn && !victim->IsDead()) {
			_cut->since += a_dt;
			float along = 0.5f;
			if (int limb = BladeContact(a_player, victim.get(), along)) {
				if (limb != _cut->limb) {
					logger::info("    the blade goes through {} at {:.2f}", limb == 5 ? std::string("the neck") : std::format("limb {}", limb), along);
				}
				_cut->limb = limb;
				_cut->along = along;
				_cut->since = 0.0f;
			}
		}
		if (vIn && !_play.victimIn) {
			_play.victimIn = true;
			logger::info("    enemy in the pair after {:.2f}s", _play.timer);
			if (victim && _play.km) {
				Learn(a_player, victim.get(), _play.km);
			}
			// Flesh and Steel: a limb or the head comes off once the victim is dead (not for a killmove that
			// takes the head itself)
			auto& st = Settings::Get();
			std::uniform_real_distribution<float> roll(0.0f, 1.0f);
			bool decapAnim = _play.km && Lower(_play.km->event + _play.km->editorID).find("decap") != std::string::npos;
			if (victim && st.dismember && !decapAnim && HasBlade(a_player) && GetModuleHandleW(L"Dismemberment.dll") && roll(_rng) < st.dismemberChance) {
				_cut = Cut{ victim->GetHandle() };  // the limb: where the blade goes through (BladeContact), else none
				g_seen = BladeSeen{};
				static bool watching = [] {
					if (auto src = SKSE::GetModCallbackEventSource()) {
						static CutWatcher watcher;
						src->AddEventSink(&watcher);
					}
					return true;
				}();
				(void)watching;
				std::scoped_lock l(g_cutLock);
				g_cutBodies.erase(victim->GetFormID());
			}
			if (auto km = _play.km) {
				km->started++;
				_recent.push_back(km->event);
				while (static_cast<int>(_recent.size()) > Settings::Get().noRepeat) {
					_recent.pop_front();
				}
			}
		}
		// accepted, but nothing started: a record that only looks like a killmove - leave it out
		if (!_play.playerIn && _play.timer > 0.6f) {
			if (_play.km) {
				logger::info("  {} did not start - left out until the game restarts", _play.km->editorID);
				_sessionBlocked.insert(_play.km->editorID);
				_hasKillmove.clear();
			}
			_lastResult = "did not start";
			_play = Play{};
			return;
		}
		// the player plays it alone (T-pose): stop it
		if (_play.playerIn && !_play.victimIn && _play.timer > 0.5f) {
			logger::info("  the enemy did not join - stopped");
			static const RE::BSFixedString kDefault("IdleForceDefaultState");
			a_player->NotifyAnimationGraph(kDefault);
			_lastResult = "the enemy did not join";
			_play = Play{};
			return;
		}
		// healing during the pair changes nothing: it ends with a kill
		if (_play.victimIn && victim && !victim->IsDead()) {
			if (auto avo = victim->AsActorValueOwner(); avo && avo->GetActorValue(RE::ActorValue::kHealth) > 1.0f) {
				avo->DamageActorValue(RE::ActorValue::kHealth, avo->GetActorValue(RE::ActorValue::kHealth) - 1.0f);
			}
		}
		// Over when both are out of it. A dead enemy's graph can stay "synced" for good (it no longer updates):
		// then the player alone decides - that stuck enemy kept Zan busy and the key did nothing any more.
		bool vCounts = vIn && victim && !victim->IsDead();
		bool timeout = _play.timer > 40.0f;
		if (!timeout && (pIn || vCounts || !_play.victimIn)) {
			_play.endTimer = 0.0f;
			return;
		}
		_play.endTimer += a_dt;
		if (!timeout && _play.endTimer < 0.1f) {
			return;
		}
		logger::info("    pair over after {:.1f}s{}", _play.timer, timeout ? " (timed out)" : (vIn ? " (the dead enemy still showed as in it)" : ""));
		_finish = _play.victim;
		_finishTimer = 0.0f;
		_play = Play{};
		FinishTick(a_player, 0.0f);
	}

	// The killmove is over: the enemy has to end up really dead. A creature killmove can leave it alive, or
	// stuck "dying" on its feet (a giant stood there, no longer hostile): killed, then forced dead.
	// Asks Flesh and Steel (its Papyrus functions FleshAndSteel.Decapitate / SeverLimb) to cut, once the victim is
	// dead; asked again a few times if it is not ready for it yet
	void Core::CutTick(float a_dt)
	{
		if (!_cut) {
			return;
		}
		auto& c = *_cut;
		c.age += a_dt;
		c.wait -= a_dt;
		auto victim = c.victim.get();
		if (!victim || c.age > 20.0f) {
			_cut.reset();
			return;
		}
		if (c.tries > 0 && g_cutAnswer == 1) {
			logger::info("    Flesh and Steel cut {}", c.limb == 5 ? "the head" : std::format("limb {}", c.limb));
			_cut.reset();
			return;
		}
		if (!victim->IsDead() || c.wait > 0.0f) {
			return;
		}
		if (c.tries == 0 && (c.limb == 0 || c.since > 1.5f)) {
			// the blade went through no limb (or long before the end): nothing comes off out of nowhere
			logger::info("    blade ({}, {:.0f} long) came closest to: right arm {:.0f}, left arm {:.0f}, right leg {:.0f}, left leg {:.0f}, neck {:.0f}{}",
				g_seen.how, g_seen.length, g_seen.closest[1], g_seen.closest[2], g_seen.closest[3], g_seen.closest[4], g_seen.closest[5],
				g_seen.missingBones ? " (some bones not found)" : "");
			if (c.limb == 0) {
				logger::info("    the blade went through no limb - no cut");
			} else {
				logger::info("    the blade last went through a limb {:.1f}s before the end - no cut", c.since);
			}
			_cut.reset();
			return;
		}
		if (c.tries == 0 && WasCut(victim->GetFormID())) {
			logger::info("    Flesh and Steel already cut the victim itself - no second cut");
			_cut.reset();
			return;
		}
		if (c.tries >= 5) {
			logger::info("    Flesh and Steel did not cut (limb {})", c.limb);
			_cut.reset();
			return;
		}
		auto vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
		if (!vm) {
			_cut.reset();
			return;
		}
		++c.tries;
		c.wait = 0.6f;
		g_cutAnswer = 0;
		RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> callback(new CutAnswer());
		RE::Actor* a = victim.get();
		bool sent = c.limb == 5 ? vm->DispatchStaticCall("FleshAndSteel", "Decapitate", RE::MakeFunctionArguments(std::move(a)), callback) :
		                          vm->DispatchStaticCall("FleshAndSteel", "SeverLimb", RE::MakeFunctionArguments(std::move(a), int(c.limb), float(c.along)), callback);
		if (!sent) {
			logger::info("    Flesh and Steel's Papyrus functions are not there");
			_cut.reset();
		}
	}

	void Core::FinishTick(RE::PlayerCharacter* a_player, float a_dt)
	{
		auto victim = _finish.get();
		auto st = victim ? victim->AsActorState() : nullptr;
		if (!victim || !st || st->GetLifeState() == RE::ACTOR_LIFE_STATE::kDead) {
			_finish.reset();
			return;
		}
		bool first = _finishTimer == 0.0f;
		_finishTimer += a_dt;
		if (first || (_finishTimer >= 0.5f && _finishTimer - a_dt < 0.5f)) {
			if (st->GetLifeState() != RE::ACTOR_LIFE_STATE::kDying) {
				victim->KillImpl(a_player, 0.0f, true, true);
			}
			if (first) {
				_finishTimer = 0.0001f;
			}
			return;
		}
		if (_finishTimer >= 4.0f) {
			logger::info("    the enemy was still not dead 4 s after the killmove - forced");
			victim->KillImmediate();
			_finish.reset();
		}
	}

	// ---------------------------------------------------------------- input / update

	// A killmove made from a Kaputt list whose event the player's behaviour graph does not have is refused every
	// time (animations not generated by Pandora, a wrong name in the list): left out, once the graph is there to ask.
	void Core::CheckEvents(RE::PlayerCharacter* a_player)
	{
		if (_eventsChecked) {
			return;
		}
		RE::BSTSmartPointer<RE::BSAnimationGraphManager> mgr;
		if (!a_player->GetAnimationGraphManager(mgr) || !mgr) {
			return;
		}
		std::unordered_set<std::string> events;
		for (auto& g : mgr->graphs) {
			auto bg = g ? g->behaviorGraph : nullptr;
			auto data = bg ? bg->data.get() : nullptr;
			auto strings = data ? data->stringData.get() : nullptr;
			if (!strings) {
				continue;
			}
			for (auto& e : strings->eventNames) {
				if (e.c_str()) {
					events.insert(Lower(e.c_str()));
				}
			}
		}
		if (events.size() < 100) {
			return;  // not read properly - check nothing
		}
		_eventsChecked = true;
		std::set<std::string> missing;
		// Only the killmoves Zan made from a Kaputt list: the event lists read here miss some animations that do
		// play (killmoves for creatures, a few added by mods), so records from plugins are kept.
		for (auto& km : _all) {
			if (km.runtime && !events.contains(Lower(km.event))) {
				_sessionBlocked.insert(km.editorID);
				_hasKillmove.clear();
				missing.insert(std::string(SourceName(km.source)) + ": " + km.event);
			}
		}
		logger::info("Behaviour check: {} events; {} killmove animations missing from it and left out", events.size(), missing.size());
		for (auto& m : missing) {
			logger::info("  missing {}", m);
		}
	}

	void Core::OnKey()
	{
		auto& s = Settings::Get();
		auto  player = RE::PlayerCharacter::GetSingleton();
		if (!s.enabled || !player) {
			return;
		}
		if (_play.active || InPair(player)) {
			logger::info("Execute: busy ({})", _play.active ? std::format("a killmove for {:.1f}s", _play.trying ? _play.tryTime : _play.timer)
			                                                       : std::string("you are in a paired animation"));
			return;
		}
		CheckEvents(player);
		UpdateMarks(player);  // this frame's health, not the last scan's
		bool tooFar = false;
		auto victim = PickVictim(player, tooFar);
		if (!victim && tooFar) {
			logger::info("Execute: the marked enemy is too far");
			Notify("\xE5\x8F\xAF\xE8\x99\x95\xE6\xB1\xBA\xE7\x9A\x84\xE6\x95\xB5\xE4\xBA\xBA\xE5\xA4\xAA\xE9\x81\xA0");  // 可處決的敵人太遠
			return;
		}
		if (!victim) {
			logger::info("Execute: no executable enemy ({} marked)", _marked.size());
			Notify("\xE9\x99\x84\xE8\xBF\x91\xE6\xB2\x92\xE6\x9C\x89\xE5\x8F\xAF\xE8\x99\x95\xE6\xB1\xBA\xE7\x9A\x84\xE6\x95\xB5\xE4\xBA\xBA");  // 附近沒有可處決的敵人
			return;
		}
		logger::info("Execute {} ({:.0f} away):", victim->GetDisplayFullName(), victim->GetPosition().GetDistance(player->GetPosition()));
		Start(player, victim, {});
	}

	void Core::Test(const std::string& a_event)
	{
		auto player = RE::PlayerCharacter::GetSingleton();
		if (!player || _play.active || InPair(player)) {
			return;
		}
		CheckEvents(player);
		auto victim = NearestEnemy(player);
		if (!victim) {
			Notify("\xE9\x99\x84\xE8\xBF\x91\xE6\xB2\x92\xE6\x9C\x89\xE6\x95\xB5\xE4\xBA\xBA");  // 附近沒有敵人
			return;
		}
		logger::info("Test on {}{}:", victim->GetDisplayFullName(), a_event.empty() ? std::string() : " - " + a_event);
		Start(player, victim, a_event);
	}

	void Core::Tick(RE::PlayerCharacter* a_player, float a_dt)
	{
		_clock += a_dt;
		_scan += a_dt;
		if (_scan >= 0.2f) {
			_scan = 0.0f;
			if (Settings::Get().enabled) {
				UpdateMarks(a_player);
			} else {
				_marked.clear();
			}
		}
		if (_play.active) {
			PlayTick(a_player, a_dt);
		}
		if (!_play.active) {
			HoldTargetLock(false);
		}
		CutTick(a_dt);
		if (_finish) {
			FinishTick(a_player, a_dt);
		}
	}

	void Core::OnPreLoad()
	{
		_play = Play{};
		_finish.reset();
		_cut.reset();
		_hasKillmove.clear();
		_marked.clear();
	}
}
