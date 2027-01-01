#pragma once

namespace Zan
{
	enum Source : int
	{
		kVanilla = 0,  // Skyrim, DLC and every other killmove mod
		kLowBlow,
		kThicc,
		kSourceCount
	};
	const char* SourceName(int a_source);

	// One killmove idle that sits in the game's idle tree
	struct Killmove
	{
		RE::TESIdleForm* idle{ nullptr };
		std::string      event;
		std::string      editorID;
		std::string      file;
		int              source{ kVanilla };
		bool             creature{ false };  // made for a creature victim
		bool             sneak{ false };     // a sneak killmove (only while sneaking)
		int              started{ 0 };
		bool             runtime{ false };  // made by Zan from a Kaputt animation list (no record in any plugin)
		unsigned         weapons{ 0 };      // runtime ones: the weapons it is for (0 = any)
	};

	struct MarkerDraw
	{
		float x;
		float y;
	};

	// one animation (event) for the custom lists - all its idle records together
	struct Animation
	{
		std::string            event;
		int                    source{ kVanilla };
		bool                   creature{ false };
		std::vector<Killmove*> records;
	};

	class Core
	{
	public:
		static Core& Get()
		{
			static Core c;
			return c;
		}

		static void InstallHooks();

		void Build();  // after data load: find the killmoves

		void OnKey();  // execute key pressed
		void Tick(RE::PlayerCharacter* a_player, float a_dt);
		void UpdateMarkerScreen();
		void OnPreLoad();

		// settings page
		bool Executing() const { return _play.active; }  // a Zan killmove is being started or playing
		void Test(const std::string& a_event = {});  // play on the nearest enemy (any health); empty = random
		std::string WeaponCategory();                // the player's current custom-list category

		std::vector<MarkerDraw> Markers()
		{
			std::scoped_lock l(_markerLock);
			return _markers;
		}

		const std::vector<Killmove>&  All() const { return _all; }
		const std::vector<Animation>& Animations() const { return _animations; }
		const std::string&            LastResult() const { return _lastResult; }
		Killmove*                     LastPlayed() const { return _lastPlayed; }
		bool                          IsBlocked(const Killmove* a_km) const { return _blocked.contains(a_km->editorID); }
		void                          Block(Killmove* a_km);
		void                          ClearBlocked();
		std::size_t                   BlockedCount() const { return _blocked.size(); }

	private:
		struct Mark
		{
			RE::ActorHandle handle;
			float           last{ 0.0f };  // clock when it was last below the threshold
			bool            stealth{ false };  // marked only because the player is sneaking unseen
		};

		// a direct play in progress
		struct Play
		{
			bool                   active{ false };
			bool                   trying{ true };  // still asking the game to start it
			RE::ActorHandle        victim;
			std::vector<Killmove*> order;  // what to try, in order
			std::size_t            index{ 0 };
			float                  tryTime{ 0.0f };
			int                    refusals{ 0 };
			Killmove*              km{ nullptr };  // the one that started
			float                  timer{ 0.0f };  // since it was accepted
			bool                   playerIn{ false };
			bool                   victimIn{ false };
			float                  endTimer{ 0.0f };
			std::set<Killmove*>    refused;  // animations refused for their whole turn
			std::size_t            placed{ SIZE_MAX };  // the order index the enemy was put in place for
			int                    settle{ 0 };         // frames still to wait after placing it
			RE::NiPoint3           playerFrom;          // where the player stood before the pair
		};

		Core() = default;

		bool                   IsExecutable(RE::PlayerCharacter* a_player, RE::Actor* a_actor) const;
		void                   UpdateMarks(RE::PlayerCharacter* a_player);
		RE::Actor*             PickVictim(RE::PlayerCharacter* a_player, bool& a_tooFar);
		void                   ImportKaputt();
		RE::Actor*             NearestEnemy(RE::PlayerCharacter* a_player);
		std::vector<Killmove*> Order(RE::PlayerCharacter* a_player, RE::Actor* a_victim, const std::string& a_only);
		void                   Start(RE::PlayerCharacter* a_player, RE::Actor* a_victim, const std::string& a_only);
		bool                   TryStart(RE::PlayerCharacter* a_player, RE::Actor* a_victim);
		void                   CheckEvents(RE::PlayerCharacter* a_player);
		bool                   HasKillmove(RE::PlayerCharacter* a_player, RE::Actor* a_victim);
		bool                   Place(RE::PlayerCharacter* a_player, RE::Actor* a_victim, const Killmove* a_km);
		bool                   IsBack(const Killmove& a_km) const;
		void                   HoldTargetLock(bool a_hold);
		void                   CutTick(float a_dt);
		void                   Learn(RE::PlayerCharacter* a_player, RE::Actor* a_victim, const Killmove* a_km);
		void                   LoadOffsets();
		void                   SaveOffsets() const;
		void                   FinishTick(RE::PlayerCharacter* a_player, float a_dt);
		void                   PlayTick(RE::PlayerCharacter* a_player, float a_dt);

		std::vector<Killmove>                 _all;
		std::vector<Animation>                _animations;
		std::unordered_map<RE::FormID, Mark>  _marked;
		float                                 _scan{ 0.0f };
		float                                 _clock{ 0.0f };
		Play                                  _play;
		std::deque<std::string>               _recent;
		std::mt19937                          _rng{ std::random_device{}() };
		std::string                           _lastResult;
		Killmove*                             _lastPlayed{ nullptr };
		std::unordered_set<std::string>       _blocked;
		bool                                  _eventsChecked{ false };
		bool                                  _quiet{ false };
		// Flesh and Steel: the cut waiting for the victim to die
		struct Cut
		{
			RE::ActorHandle victim;
			int             limb{ 0 };  // 1 right arm, 2 left arm, 3 right leg, 4 left leg, 5 head; 0 = the blade has not met one yet
			float           along{ 0.5f };  // where on the limb: 0 the shoulder/hip, 1 the wrist/ankle
			float           since{ 1e9f };  // seconds since the blade last went through a limb
			int             tries{ 0 };
			float           wait{ 0.0f };
			float           age{ 0.0f };
		};
		std::optional<Cut>                    _cut;
		bool                                  _ignoreStealth{ false };  // Order(): the normal killmoves after all
		struct Offset
		{
			float forward{ 0.0f };  // the enemy's place in front of the player, in the player's frame
			float side{ 0.0f };
			float turn{ 0.0f };     // the enemy's heading relative to the player's
		};
		std::map<std::string, Offset>         _offsets;  // per animation event, as the pair placed them                   // Order() without logging
		std::unordered_map<std::uint64_t, bool> _hasKillmove;                    // race + weapon + sneaking -> any killmove
		RE::ActorHandle                       _finish;                           // a killmove victim to see dead
		float                                 _finishTimer{ 0.0f };
		std::unordered_map<std::string, int>  _strikes;  // refused while another animation was accepted
		std::unordered_set<std::string>       _sessionBlocked;  // accepted but never started: left out until restart
		std::mutex                            _markerLock;
		std::vector<MarkerDraw>               _markers;
	};
}
