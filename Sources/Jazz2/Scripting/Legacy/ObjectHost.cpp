#if defined(WITH_ANGELSCRIPT)

#include "ObjectHost.h"
#include "WorldCanvas.h"
#include "AnimationTables.h"
#include "EventTranslator.h"
#include "../LevelScriptLoader.h"
#include "../../ContentResolver.h"
#include "../../ILevelHandler.h"
#include "../../LevelHandler.h"
#include "../../Actors/Explosion.h"
#include "../../Actors/Player.h"
#include "../../Actors/Collectibles/CollectibleBase.h"
#include "../../Actors/Collectibles/FoodCollectible.h"
#include "../../Actors/Collectibles/GemGiant.h"
#include "../../Actors/Enemies/Dragon.h"
#include "../../Actors/Enemies/Bat.h"
#include "../../Actors/Enemies/Bee.h"
#include "../../Actors/Enemies/Doggy.h"
#include "../../Actors/Enemies/Dragonfly.h"
#include "../../Actors/Enemies/EnemyBase.h"
#include "../../Actors/Enemies/MadderHatter.h"
#include "../../Actors/Enemies/Monkey.h"
#include "../../Actors/Enemies/Rapier.h"
#include "../../Actors/Enemies/Sparks.h"
#include "../../Actors/Enemies/Bosses/BossBase.h"
#include "../../Actors/Enemies/Bosses/Bubba.h"
#include "../../Actors/Enemies/Bosses/Uterus.h"
#include "../../Actors/Environment/AirboardGenerator.h"
#include "../../Actors/Environment/AmbientSound.h"
#include "../../Actors/Environment/BonusWarp.h"
#include "../../Actors/Environment/Checkpoint.h"
#include "../../Actors/Environment/Moth.h"
#include "../../Actors/Environment/Spring.h"
#include "../../Actors/Environment/SwingingVine.h"
#include "../../Actors/Solid/GenericContainer.h"
#include "../../Actors/Solid/MovingPlatform.h"
#include "../../Actors/Solid/PinballBumper.h"
#include "../../Actors/Solid/TriggerCrate.h"
#include "../../Actors/Weapons/RFShot.h"
#include "../../Actors/Weapons/ShieldFireShot.h"
#include "../../Actors/Weapons/ShieldLaserShot.h"
#include "../../Actors/Weapons/ShieldLightningShot.h"
#include "../../Actors/Weapons/ShieldWaterShot.h"
#include "../../Actors/Weapons/ShotBase.h"
#include "../../Actors/Weapons/TNT.h"
#include "../../Events/EventMap.h"
#include "../../Tiles/TileMap.h"

#if defined(WITH_MULTIPLAYER)
#	include "../../Multiplayer/MpLevelHandler.h"
#endif

#include <algorithm>
#include <cfloat>
#include <cstring>


namespace Jazz2::Scripting::Legacy
{
	namespace
	{
		// Value of BEHAVIOR::DEFAULT, the behavior the object has in the game
		constexpr std::uint32_t DefaultBehavior = UINT32_MAX;

		// BEHAVIOR::SPRING, measured in JJ2+: frame 0 for 2 ticks, then 1-4 for 4 ticks each, -1 at rest
		std::int32_t GetSpringBounceFrame(const Actors::Environment::Spring* spring)
		{
			float time = spring->GetTimeSinceLaunch();
			std::int32_t ticks = (time >= 0.0f ? std::int32_t(time * 70.0f / 60.0f + 0.5f) : 18);
			return (ticks < 18 ? (ticks + 2) / 4 : -1);
		}

		// HANDLING::Player and HANDLING::Bullet of JJ2+
		constexpr std::uint32_t hPLAYERBULLET = 1;
		constexpr std::uint32_t hENEMYBULLET = 2;
		constexpr std::uint32_t hPARTICLE = 3;
		constexpr std::uint32_t hEXPLOSION = 4;
		constexpr std::uint32_t hPICKUP = 5;
		constexpr std::uint32_t hDELAYEDPICKUP = 6;
		constexpr std::uint32_t hHURT = 7;
		constexpr std::uint32_t hSPECIAL = 8;
		constexpr std::uint32_t hDYING = 9;
		constexpr std::uint32_t hSPECIALDONE = 10;
		constexpr std::uint32_t hSELFCOLLISION = 11;
		constexpr std::uint32_t hIGNOREBULLET = 1;
		constexpr std::uint32_t hDESTROYBULLET = 2;
		constexpr std::uint32_t hDETECTBULLET = 3;

		// A delayed pickup is collected as a pickup, without the delay
		constexpr std::uint32_t ResolveSetPlayerHandling(std::uint32_t handling)
		{
			return (handling == hDELAYEDPICKUP ? hPICKUP : handling);
		}

		// The states BEHAVIOR::DRAGONFLY has, and the ones of an object that doesn't run it yet
		bool IsDragonflyState(std::int8_t state)
		{
			return (state == sSTART || state == sSTILL || state == sWALK || state == sIDLE || state == sFLY || state == sFLOAT ||
				state == sATTACK || state == sSTOP);
		}

		// The same of BEHAVIOR::BUBBA
		bool IsBubbaState(std::int8_t state)
		{
			return (state == sSTART || state == sSTILL || state == sWALK || state == sIDLE || state == sJUMP || state == sFALL ||
				state == sEXTRA || state == sATTACK || state == sROTATE || state == sDONE);
		}

		// The same of BEHAVIOR::UTERUS
		bool IsUterusState(std::int8_t state)
		{
			return (state == sSTART || state == sSTILL || state == sWALK || state == sFLY || state == sATTACK || state == sEXTRA ||
				state == sDONE || state == sDELAYEDSTART);
		}

		// CREATOR::Type of JJ2+
		constexpr std::uint32_t cOBJECT = 0;
		constexpr std::uint32_t cLEVEL = 0x4000;
		constexpr std::uint32_t cPLAYER = 0x8000;

		// What a bullet of a player of a client draws follows the player as drawn here (a sword)
		Vector2f GetCreatorDrawShift(LevelScriptLoader* levelScripts, const jjOBJ& obj)
		{
			if (obj.get_creatorType() != cPLAYER) {
				return Vector2f::Zero;
			}
			Actors::Player* player = levelScripts->GetPlayerByScriptID(obj.get_creatorID());
			return (player != nullptr ? player->GetDrawnPosOffset() : Vector2f::Zero);
		}

		// BEHAVIOR::EXPLOSION2 of JJ2+, the end of a collected pickup
		constexpr std::uint32_t BehaviorExplosion2 = aCOUNT + 21;
		// BEHAVIOR::WALKINGENEMY of JJ2+
		constexpr std::uint32_t BehaviorWalkingEnemy = aCOUNT + 1;
		// BEHAVIOR::MONKEYBULLET of JJ2+, a banana thrown by a monkey
		constexpr std::uint32_t BehaviorMonkeyBullet = aCOUNT + 13;

		// The `playerHandling` the template of the objects of an event has before a script changes it, as measured in the
		// original: PICKUP for the pickups - ammo, coins, gems, food and the power-ups collected by touching them -, PLAYERBULLET
		// for the bullets of the players, SPECIAL for what any bullet or attack breaks (ammo crates, the giant gem, the shield
		// monitors), PARTICLE for shards and explosions, and ENEMY (0) for the rest, which the game handles on its own anyway
		// (see ScriptObjectHost::OnCollision())
		std::uint32_t GetDefaultPlayerHandling(std::uint8_t eventId)
		{
			if ((eventId >= aPLAYERBULLET1 && eventId <= aPLAYERBULLETC3) || eventId == aPLAYERLASER) {
				return hPLAYERBULLET;
			}
			switch (eventId) {
				case aGUN3AMMO15: case aGUN2AMMO15: case aGUN4AMMO15: case aGUN5AMMO15: case aGUN6AMMO15:
				case aSUPERREDGEM:
				case aFIRESHIELD: case aWATERSHIELD: case aLIGHTSHIELD: case aLASERSHIELD:
					return hSPECIAL;
				case aSHARD: case aEXPLOSION: case aBOUNCEONCE:
					return hPARTICLE;
				case aPINLEFTPADDLE: case aPINRIGHTPADDLE:
					return hSELFCOLLISION;
				case aREDGEMTEMP:
				case aGUN3AMMO3: case aGUN2AMMO3: case aGUN4AMMO3: case aGUN5AMMO3:
				case aGUN6AMMO3: case aGUN7AMMO3: case aGUN8AMMO3: case aGUN9AMMO3:
				case aSILVERCOIN: case aGOLDCOIN:
				case aGUNFASTFIRE:
				case aREDGEM: case aGREENGEM: case aBLUEGEM: case aPURPLEGEM:
				case aENERGYUP: case aFULLENERGY:
				case aFASTFEET: case aEXTRALIFE: case aINVINCIBILITY: case aEXTRATIME: case aFREEZER: case aSTOPWATCH:
				case aFLYCARROT: case aAIRBOARD:
				case aRECTREDGEM: case aRECTGREENGEM: case aRECTBLUEGEM:
					return hPICKUP;
				default:
					// Food, two runs of the events
					return ((eventId >= aAPPLE && eventId <= aSTRAWBERRY) || (eventId >= aLEMON && eventId <= aCHEESE) ? hPICKUP : 0);
			}
		}

		// The animations the templates of the objects have in JJ2+ before a script changes them, by the event - as measured
		// in JJ2+ over the levels of the original and of a few custom episodes, `mCOUNT` where there's none, an event that
		// isn't listed has none or its set wasn't loaded in any of them
		constexpr PresetAnimation PresetAnimations[] = {
			{ aPLAYERBULLET1, mAMMO, 17, mAMMO, 80 },
			{ aPLAYERBULLET2, mAMMO, 23, mAMMO, 4 },
			{ aPLAYERBULLET3, mAMMO, 27, mAMMO, 82 },
			{ aPLAYERBULLET4, mAMMO, 37, mAMMO, 5 },
			{ aPLAYERBULLET5, mAMMO, 45, mAMMO, 3 },
			{ aPLAYERBULLET6, mAMMO, 55, mCOUNT, 0 },
			{ aPLAYERBULLET8, mAMMO, 60, mAMMO, 80 },
			{ aPLAYERBULLET9, mAMMO, 75, mCOUNT, 0 },
			{ aPLAYERBULLETP1, mAMMO, 20, mAMMO, 80 },
			{ aPLAYERBULLETP2, mAMMO, 26, mAMMO, 4 },
			{ aPLAYERBULLETP3, mAMMO, 30, mAMMO, 82 },
			{ aPLAYERBULLETP4, mAMMO, 42, mAMMO, 5 },
			{ aPLAYERBULLETP5, mAMMO, 50, mAMMO, 3 },
			{ aPLAYERBULLETP6, mAMMO, 58, mCOUNT, 0 },
			{ aPLAYERBULLETP8, mAMMO, 63, mAMMO, 80 },
			{ aPLAYERBULLETP9, mAMMO, 75, mCOUNT, 0 },
			{ aPLAYERBULLETC1, mAMMO, 14, mCOUNT, 0 },
			{ aPLAYERBULLETC2, mAMMO, 8, mCOUNT, 0 },
			{ aPLAYERBULLETC3, mAMMO, 11, mCOUNT, 0 },
			{ aCATSMOKE, mCATERPIL, 6, mCOUNT, 0 },
			{ aREDGEMTEMP, mPICKUPS, 35, mPICKUPS, 86 },
			{ aUTERUSEL, mUTERUS, 6, mAMMO, 7 },
			{ aBIRD, mCOUNT, 0, mBIRD, 5 },
			{ aBUBBLE, mCOMMON, 1, mCOUNT, 0 },
			{ aGUN3AMMO3, mAMMO, 29, mPICKUPS, 86 },
			{ aGUN2AMMO3, mAMMO, 25, mPICKUPS, 86 },
			{ aGUN4AMMO3, mAMMO, 34, mPICKUPS, 86 },
			{ aGUN5AMMO3, mAMMO, 49, mPICKUPS, 86 },
			{ aGUN6AMMO3, mAMMO, 57, mPICKUPS, 86 },
			{ aGUN7AMMO3, mAMMO, 59, mPICKUPS, 86 },
			{ aGUN8AMMO3, mAMMO, 62, mPICKUPS, 86 },
			{ aGUN9AMMO3, mAMMO, 68, mPICKUPS, 86 },
			{ aTURTLESHELL, mTURTLE, 4, mCOUNT, 0 },
			{ aSWINGVINE, mVINE, 0, mCOUNT, 0 },
			{ aBOMB, mAMMO, 1, mAMMO, 81 },
			{ aSILVERCOIN, mPICKUPS, 84, mPICKUPS, 86 },
			{ aGOLDCOIN, mPICKUPS, 37, mPICKUPS, 86 },
			{ aGUNCRATE, mPICKUPS, 5, mPICKUPS, 5 },
			{ aCARROTCRATE, mPICKUPS, 5, mPICKUPS, 5 },
			{ a1UPCRATE, mPICKUPS, 5, mPICKUPS, 5 },
			{ aGEMBARREL, mPICKUPS, 3, mCOUNT, 0 },
			{ aCARROTBARREL, mPICKUPS, 3, mCOUNT, 0 },
			{ a1UPBARREL, mPICKUPS, 3, mCOUNT, 0 },
			{ aBOMBCRATE, mPICKUPS, 5, mPICKUPS, 5 },
			{ aGUN3AMMO15, mPICKUPS, 55, mAMMO, 71 },
			{ aGUN2AMMO15, mPICKUPS, 54, mAMMO, 71 },
			{ aGUN4AMMO15, mPICKUPS, 56, mAMMO, 71 },
			{ aGUN5AMMO15, mPICKUPS, 57, mAMMO, 71 },
			{ aGUN6AMMO15, mPICKUPS, 58, mAMMO, 71 },
			{ aTNT, mAMMO, 59, mAMMO, 77 },
			{ aAIRBOARDGENERATOR, mPICKUPS, 86, mCOUNT, 0 },
			{ aFROZENGREENSPRING, mSPRING, 5, mCOUNT, 0 },
			{ aGUNFASTFIRE, mPICKUPS, 29, mPICKUPS, 86 },
			{ aSPRINGCRATE, mPICKUPS, 5, mPICKUPS, 5 },
			{ aREDGEM, mPICKUPS, 35, mPICKUPS, 86 },
			{ aGREENGEM, mPICKUPS, 35, mPICKUPS, 86 },
			{ aBLUEGEM, mPICKUPS, 35, mPICKUPS, 86 },
			{ aPURPLEGEM, mPICKUPS, 35, mPICKUPS, 86 },
			{ aSUPERREDGEM, mPICKUPS, 34, mPICKUPS, 86 },
			{ aGUNBARREL, mPICKUPS, 3, mCOUNT, 0 },
			{ aGEMCRATE, mPICKUPS, 5, mPICKUPS, 5 },
			{ aMORPHMONITOR, mPICKUPS, 70, mAMMO, 71 },
			{ aENERGYUP, mPICKUPS, 21, mPICKUPS, 86 },
			{ aFULLENERGY, mPICKUPS, 82, mPICKUPS, 86 },
			{ aFIRESHIELD, mPICKUPS, 31, mAMMO, 71 },
			{ aWATERSHIELD, mPICKUPS, 10, mAMMO, 71 },
			{ aLIGHTSHIELD, mPICKUPS, 51, mAMMO, 71 },
			{ aFASTFEET, mPICKUPS, 33, mPICKUPS, 86 },
			{ aEXTRALIFE, mPICKUPS, 0, mPICKUPS, 86 },
			{ aENDOFLEVELPOST, mPICKUPS, 28, mCOUNT, 0 },
			{ aSAVEPOST, mPICKUPS, 14, mCOUNT, 0 },
			{ aBONUSLEVELPOST, mBONUS, 1, mCOUNT, 0 },
			{ aREDSPRING, mSPRING, 7, mCOUNT, 0 },
			{ aGREENSPRING, mSPRING, 5, mCOUNT, 0 },
			{ aBLUESPRING, mSPRING, 0, mCOUNT, 0 },
			{ aINVINCIBILITY, mPICKUPS, 72, mPICKUPS, 86 },
			{ aEXTRATIME, mPICKUPS, 87, mPICKUPS, 86 },
			{ aFREEZER, mPICKUPS, 42, mPICKUPS, 86 },
			{ aHREDSPRING, mSPRING, 8, mCOUNT, 0 },
			{ aHGREENSPRING, mSPRING, 6, mCOUNT, 0 },
			{ aHBLUESPRING, mSPRING, 1, mCOUNT, 0 },
			{ aBIRDMORPHMONITOR, mPICKUPS, 68, mAMMO, 71 },
			{ aTRIGGERCRATE, mPICKUPS, 52, mCOUNT, 0 },
			{ aFLYCARROT, mPICKUPS, 40, mPICKUPS, 86 },
			{ aRECTREDGEM, mPICKUPS, 22, mPICKUPS, 86 },
			{ aRECTGREENGEM, mPICKUPS, 22, mPICKUPS, 86 },
			{ aRECTBLUEGEM, mPICKUPS, 22, mPICKUPS, 86 },
			{ aTUFTURT, mTUFTURT, 0, mAMMO, 81 },
			{ aTUFBOSS, mTUFBOSS, 5, mAMMO, 80 },
			{ aLABRAT, mLABRAT, 2, mAMMO, 80 },
			{ aDRAGON, mDRAGON, 1, mAMMO, 80 },
			{ aLIZARD, mLIZARD, 4, mAMMO, 80 },
			{ aBUMBEE, mBUMBEE, 0, mAMMO, 80 },
			{ aRAPIER, mRAPIER, 2, mAMMO, 80 },
			{ aSPARK, mSPARK, 0, mAMMO, 80 },
			{ aBAT, mBAT, 1, mAMMO, 80 },
			{ aSUCKER, mSUCKER, 6, mAMMO, 80 },
			{ aCATERPILLAR, mCATERPIL, 3, mCOUNT, 0 },
			{ aCHESHIRE1, mCAT, 2, mAMMO, 81 },
			{ aCHESHIRE2, mCOUNT, 0, mAMMO, 81 },
			{ aHATTER, mHATTER, 4, mAMMO, 81 },
			{ aBILSYBOSS, mBILSBOSS, 4, mAMMO, 80 },
			{ aSKELETON, mSKELETON, 2, mAMMO, 81 },
			{ aDOGGYDOGG, mDOG, 1, mAMMO, 81 },
			{ aNORMTURTLE, mTURTLE, 7, mAMMO, 81 },
			{ aHELMUT, mHELMUT, 1, mAMMO, 80 },
			{ aDEMON, mDEMON, 2, mAMMO, 81 },
			{ aDRAGONFLY, mDRAGFLY, 0, mAMMO, 80 },
			{ aMONKEY, mMONKEY, 6, mAMMO, 80 },
			{ aFATCHK, mFATCHK, 1, mAMMO, 80 },
			{ aFENCER, mFENCER, 1, mAMMO, 80 },
			{ aFISH, mFISH, 1, mAMMO, 80 },
			{ aMOTH, mMOTH, 3, mCOUNT, 0 },
			{ aSTEAM, mSTEAM, 0, mCOUNT, 0 },
			{ aROCK, mROCK, 0, mCOUNT, 0 },
			{ aGUN1POWER, mPICKUPS, 60, mAMMO, 71 },
			{ aGUN2POWER, mPICKUPS, 61, mAMMO, 71 },
			{ aGUN3POWER, mPICKUPS, 62, mAMMO, 71 },
			{ aGUN4POWER, mPICKUPS, 63, mAMMO, 71 },
			{ aGUN5POWER, mPICKUPS, 64, mAMMO, 71 },
			{ aGUN6POWER, mPICKUPS, 65, mAMMO, 71 },
			{ aPINLEFTPADDLE, mPINBALL, 4, mCOUNT, 0 },
			{ aPINRIGHTPADDLE, mPINBALL, 5, mCOUNT, 0 },
			{ aPIN500BUMP, mPINBALL, 1, mCOUNT, 0 },
			{ aPINCARROTBUMP, mPINBALL, 3, mCOUNT, 0 },
			{ aAPPLE, mPICKUPS, 1, mPICKUPS, 86 },
			{ aBANANA, mPICKUPS, 2, mPICKUPS, 86 },
			{ aCHERRY, mPICKUPS, 16, mPICKUPS, 86 },
			{ aORANGE, mPICKUPS, 71, mPICKUPS, 86 },
			{ aPEAR, mPICKUPS, 74, mPICKUPS, 86 },
			{ aPRETZEL, mPICKUPS, 79, mPICKUPS, 86 },
			{ aSTRAWBERRY, mPICKUPS, 81, mPICKUPS, 86 },
			{ aQUEENBOSS, mQUEEN, 3, mCOUNT, 0 },
			{ aFLOATSUCKER, mSUCKER, 4, mAMMO, 80 },
			{ aLEMON, mPICKUPS, 48, mPICKUPS, 86 },
			{ aLIME, mPICKUPS, 50, mPICKUPS, 86 },
			{ aTHING, mPICKUPS, 89, mPICKUPS, 86 },
			{ aWMELON, mPICKUPS, 92, mPICKUPS, 86 },
			{ aPEACH, mPICKUPS, 73, mPICKUPS, 86 },
			{ aGRAPES, mPICKUPS, 38, mPICKUPS, 86 },
			{ aLETTUCE, mPICKUPS, 49, mPICKUPS, 86 },
			{ aEGGPLANT, mPICKUPS, 26, mPICKUPS, 86 },
			{ aCUCUMB, mPICKUPS, 23, mPICKUPS, 86 },
			{ aCOKE, mPICKUPS, 20, mPICKUPS, 86 },
			{ aPEPSI, mPICKUPS, 75, mPICKUPS, 86 },
			{ aMILK, mPICKUPS, 53, mPICKUPS, 86 },
			{ aPIE, mPICKUPS, 76, mPICKUPS, 86 },
			{ aCAKE, mPICKUPS, 12, mPICKUPS, 86 },
			{ aDONUT, mPICKUPS, 25, mPICKUPS, 86 },
			{ aCUPCAKE, mPICKUPS, 24, mPICKUPS, 86 },
			{ aCHIPS, mPICKUPS, 18, mPICKUPS, 86 },
			{ aCANDY1, mPICKUPS, 13, mPICKUPS, 86 },
			{ aCHOCBAR, mPICKUPS, 19, mPICKUPS, 86 },
			{ aICECREAM, mPICKUPS, 43, mPICKUPS, 86 },
			{ aBURGER, mPICKUPS, 11, mPICKUPS, 86 },
			{ aPIZZA, mPICKUPS, 77, mPICKUPS, 86 },
			{ aFRIES, mPICKUPS, 32, mPICKUPS, 86 },
			{ aCHICKLEG, mPICKUPS, 17, mPICKUPS, 86 },
			{ aSANDWICH, mPICKUPS, 80, mPICKUPS, 86 },
			{ aTACOBELL, mPICKUPS, 88, mPICKUPS, 86 },
			{ aWEENIE, mPICKUPS, 91, mPICKUPS, 86 },
			{ aHAM, mPICKUPS, 39, mPICKUPS, 86 },
			{ aCHEESE, mPICKUPS, 15, mPICKUPS, 86 },
			{ aFLOATLIZARD, mLIZARD, 2, mAMMO, 80 },
			{ aSTANDMONKEY, mMONKEY, 2, mAMMO, 80 },
			{ aDESTRUCTSCENERY, mDESTSCEN, 0, mCOUNT, 0 },
			{ aDESTRUCTSCENERYBOMB, mDESTSCEN, 0, mCOUNT, 0 },
			{ aCOLLAPSESCENERY, mDESTSCEN, 0, mCOUNT, 0 },
			{ aSTOMPSCENERY, mDESTSCEN, 0, mCOUNT, 0 },
			{ aGEMSTOMP, mDESTSCEN, 0, mCOUNT, 0 },
			{ aRAVEN, mRAVEN, 1, mAMMO, 80 },
			{ aTUBETURTLE, mTUBETURT, 0, mAMMO, 80 },
			{ aGEMRING, mPICKUPS, 35, mCOUNT, 0 },
			{ aROTSMALLTREE, mSMALTREE, 0, mCOUNT, 0 },
			{ aUTERUS, mUTERUS, 2, mCOUNT, 0 },
			{ aCRAB, mUTERUS, 7, mAMMO, 81 },
			{ aROCKTURT, mCOUNT, 0, mAMMO, 80 },
			{ aBUBBA, mBUBBA, 0, mAMMO, 80 },
			{ aDEVILDEVAN, mDEVILDEVAN, 8, mAMMO, 80 },
			{ aDEVANROBOT, mDEVAN, 1, mCOUNT, 0 },
			{ aROBOT, mROBOT, 3, mCOUNT, 0 },
			{ aCARROTUSPOLE, mCARROTPOLE, 0, mCOUNT, 0 },
			{ aDIAMONDUSPOLE, mDIAMPOLE, 0, mCOUNT, 0 },
			{ aFRUITPLATFORM, mFRUITPLAT, 0, mFRUITPLAT, 1 },
			{ aBOLLPLATFORM, mBOLLPLAT, 0, mBOLLPLAT, 1 },
			{ aGRASSPLATFORM, mGRASSPLAT, 0, mGRASSPLAT, 1 },
			{ aPINKPLATFORM, mPINKPLAT, 0, mPINKPLAT, 1 },
			{ aSONICPLATFORM, mSONICPLAT, 0, mSONICPLAT, 1 },
			{ aSPIKEPLATFORM, mSPIKEPLAT, 0, mSPIKEPLAT, 1 },
			{ aSPIKEBOLL, mSPIKEBOLL, 0, mSPIKEBOLL, 1 },
			{ aGENERATOR, mPICKUPS, 86, mCOUNT, 0 },
			{ aEVA, mEVA, 1, mCOUNT, 0 },
			{ aBUBBLER, mCOMMON, 1, mCOUNT, 0 },
			{ aTNTPOWER, mCOUNT, 0, mAMMO, 71 },
			{ aGUN8POWER, mPICKUPS, 66, mAMMO, 71 },
			{ aGUN9POWER, mPICKUPS, 67, mAMMO, 71 },
			{ aSPIKEBOLL3D, mSPIKEBOLL3D, 0, mSPIKEBOLL3D, 1 },
			{ aBEES, mCOUNT, 0, mAMMO, 80 },
			{ aCOPTER, mLIZARD, 3, mAMMO, 80 },
			{ aLASERSHIELD, mCOUNT, 0, mAMMO, 71 },
			{ aSTOPWATCH, mPICKUPS, 87, mPICKUPS, 86 },
			{ aBIGROCK, mBIGROCK, 0, mAMMO, 81 },
			{ aBIGBOX, mBIGBOX, 0, mAMMO, 81 },
			{ aSONICBOSS, mSONCSHIP, 3, mCOUNT, 0 },
			{ aBUTTERFLY, mBUTTERFLY, 0, mCOUNT, 0 },
			{ aBEEBOY, mBEEBOY, 0, mAMMO, 80 },
			{ aSNOW, mSNOW, 0, mCOUNT, 0 },
			{ aTWEEDLEBOSS, mCOUNT, 0, mAMMO, 80 },
			{ aAIRBOARD, mPICKUPS, 36, mPICKUPS, 86 },
			{ aFLAG, mFLAG, 7, mFLAG, 7 },
			{ aXNORMTURTLE, mXTURTLE, 7, mAMMO, 81 },
			{ aXLIZARD, mXLIZARD, 4, mAMMO, 80 },
			{ aXFLOATLIZARD, mXLIZARD, 2, mAMMO, 80 },
			{ aXBILSYBOSS, mXBILSY, 4, mAMMO, 80 },
			{ aZCAT, mZDOG, 1, mAMMO, 81 },
			{ aZGHOST, mCOUNT, 0, mAMMO, 80 },
		};
	}

	const PresetAnimation* FindPresetAnimation(std::uint8_t eventId)
	{
		const PresetAnimation* end = PresetAnimations + arraySize(PresetAnimations);
		const PresetAnimation* it = std::lower_bound(PresetAnimations, end, eventId,
			[](const PresetAnimation& entry, std::uint8_t id) { return entry.EventID < id; });
		return (it != end && it->EventID == eventId ? it : nullptr);
	}

	namespace
	{
		// LIGHT::Type of JJ2+
		constexpr std::uint8_t lightNONE = 0;
		constexpr std::uint8_t lightPOINT = 1;
		constexpr std::uint8_t lightPOINT2 = 2;
		constexpr std::uint8_t lightNORMAL = 3;
		constexpr std::uint8_t lightFLICKER = 4;
		constexpr std::uint8_t lightBRIGHT = 5;
		constexpr std::uint8_t lightLASERBEAM = 6;
		constexpr std::uint8_t lightLASER = 7;
		constexpr std::uint8_t lightRING = 8;
		constexpr std::uint8_t lightRING2 = 9;
		constexpr std::uint8_t lightPLAYER = 10;

		// Radius of half the light of a round light of a size, as measured in JJ2+
		float GetLightRadius(std::int32_t size)
		{
			// Size 10 reaches farther than the others would have it, as measured in JJ2+
			return (size == 10 ? 46.5f : 4.2f * size + 1.0f);
		}

		// The round light of a size (LIGHT::NORMAL), fitted to the ones measured in JJ2+ - the small ones never light fully,
		// the others do up to about their radius, past which their light fades out in about 28 px
		void GetRoundLight(std::int32_t size, float& radiusNear, float& radiusFar, float& intensity)
		{
			switch (size) {
				case 1: radiusNear = 3.0f; radiusFar = 23.0f; intensity = 0.25f; break;
				case 2:
				case 3: radiusNear = 7.0f; radiusFar = 39.0f; intensity = 0.8f; break;
				case 4: radiusNear = 10.0f; radiusFar = 41.0f; intensity = 0.85f; break;
				case 5: radiusNear = 14.0f; radiusFar = 44.0f; intensity = 0.9f; break;
				default: {
					// A light is clamped to full, the intensity above it widens what's lit fully
					float radius = GetLightRadius(size);
					radiusNear = radius - 18.0f;
					radiusFar = radius + 28.0f;
					intensity = 2.0f;
					break;
				}
			}
		}

		// A number from 0 to 1, the same for the same seed
		float GetLightHash(std::uint32_t seed)
		{
			std::uint32_t h = seed * 0x9E3779B1u;
			h ^= h >> 15;
			h *= 0x2C1B3C6Du;
			h ^= h >> 12;
			return float(h & 0xFFFF) / 65535.0f;
		}

		// Smooth noise from 0 to 1 that changes about once per unit of time, the same for the same seed
		float GetLightNoise(std::uint32_t seed, float time)
		{
			auto hash = [seed](std::int32_t n) {
				std::uint32_t h = std::uint32_t(n) * 0x9E3779B1u ^ seed * 0x85EBCA77u;
				h ^= h >> 15;
				h *= 0x2C1B3C6Du;
				h ^= h >> 12;
				return float(h & 0xFFFF) / 65535.0f;
			};
			float whole = std::floor(time);
			float t = time - whole;
			t = t * t * (3.0f - 2.0f * t);
			float a = hash(std::int32_t(whole));
			float b = hash(std::int32_t(whole) + 1);
			return a + (b - a) * t;
		}

		LightEmitter& AddLight(SmallVectorImpl<LightEmitter>& lights, Vector2f pos, float radiusNear, float radiusFar,
			float intensity, float brightness = 0.0f, float ringRadius = 0.0f)
		{
			LightEmitter& light = lights.emplace_back();
			light.Pos = pos;
			light.Intensity = intensity;
			light.Brightness = brightness;
			light.RadiusNear = radiusNear;
			light.RadiusFar = radiusFar;
			light.RingRadius = ringRadius;
			return light;
		}

		// How much LIGHT::BRIGHT of a size brightens above full light, as measured in JJ2+ (none below size 8)
		float GetBrightLightBrightness(std::int32_t size)
		{
			constexpr float Measured[] = { 0.12f, 0.12f, 0.185f, 0.23f, 0.28f, 0.4f, 0.4f, 0.5f, 0.56f, 0.64f, 0.72f, 0.8f, 0.87f };
			if (size < 8) {
				return 0.0f;
			}
			if (size - 8 < std::int32_t(sizeof(Measured) / sizeof(Measured[0]))) {
				return Measured[size - 8];
			}
			return std::min(0.87f + 0.075f * float(size - 20), 1.5f);
		}
	}


	void EmitObjectLight(const jjOBJ& obj, Vector2f pos, std::int32_t gameTick, SmallVectorImpl<LightEmitter>& lights)
	{
		EmitScriptLight(obj.lightType, obj.light, std::uint32_t(obj.objectID), obj.direction, pos, gameTick, lights);
	}

	void EmitScriptLight(std::uint32_t lightType, std::int32_t size, std::uint32_t seed, std::int32_t direction, Vector2f pos,
		std::int32_t gameTick, SmallVectorImpl<LightEmitter>& lights)
	{
		// As measured in JJ2+ (except LASERBEAM), a light of no size has none
		float radiusNear, radiusFar, intensity;
		switch (lightType) {
			case lightNORMAL:
				if (size > 0) {
					GetRoundLight(size, radiusNear, radiusFar, intensity);
					AddLight(lights, pos, radiusNear, radiusFar, intensity);
				}
				break;
			case lightBRIGHT:
				// The same light, brightened above full light from size 8 on (sizes 5 and 11 light nothing in JJ2+)
				if (size > 0 && size != 5 && size != 11) {
					GetRoundLight(size, radiusNear, radiusFar, intensity);
					AddLight(lights, pos, radiusNear, radiusFar, size == 1 ? 0.06f : intensity, GetBrightLightBrightness(size));
				}
				break;
			case lightPOINT:
				// A dim point, mostly brightness, whatever the size is
				AddLight(lights, pos, 9.0f, 24.0f, 0.15f, 0.09f);
				break;
			case lightPOINT2:
				// A bright point, mostly brightness (bullets)
				AddLight(lights, pos, 6.0f, 26.0f, 0.31f, 0.45f);
				break;
			case lightFLICKER:
				// Dimmer than the round light, at random
				if (size > 0) {
					GetRoundLight(size, radiusNear, radiusFar, intensity);
					AddLight(lights, pos, radiusNear, radiusFar, 0.1f + 0.35f * GetLightNoise(seed, gameTick / 5.0f));
				}
				break;
			case lightLASERBEAM: {
				// Not measured: a line of soft light the way the object faces, 16 px per size, ending in a brighter spot
				constexpr float Spacing = 8.0f;
				float length = 16.0f * std::max<std::int32_t>(size, 1);
				float dir = (direction < 0 ? -1.0f : 1.0f);
				for (float d = 0.0f; d < length; d += Spacing) {
					AddLight(lights, Vector2f(pos.X + d * dir, pos.Y), 0.0f, 14.0f, 0.5f, 0.15f);
				}
				AddLight(lights, Vector2f(pos.X + length * dir, pos.Y), 4.0f, 20.0f, 0.7f, 0.3f);
				break;
			}
			case lightLASER: {
				// What JJ2+ illuminates an object with (an event's "illuminate" bit), whatever the size is: the same swarm of soft
				// spots as of the pickups of the game (see Actors::Collectibles::CollectibleBase::IlluminateLights)
				constexpr std::int32_t SpotCount = 20;
				// The swarm turns in units of the 60 frames in a second, a tick is shorter
				constexpr float TickTimeMult = 60.0f / 70.0f;
				for (std::int32_t i = 0; i < SpotCount; i++) {
					std::uint32_t seed = std::uint32_t(i) * 4u;
					float spotIntensity = 0.22f + 0.2f * GetLightHash(seed);
					float distance = (i < SpotCount * 3 / 10 ? 8.0f + 16.0f * GetLightHash(seed + 1u) : 24.0f + 18.0f * GetLightHash(seed + 1u));
					float speed = -(0.04f + 0.08f * GetLightHash(seed + 3u));
					float phase = std::fmod(fTwoPi * GetLightHash(seed + 2u) + speed * TickTimeMult * float(gameTick), 200.0f * fPi);
					Vector2f spotPos(pos.X + std::cos(phase + std::cos(phase * 0.33f) * 0.33f) * distance,
						pos.Y + std::sin(phase + std::sin(phase) * 0.33f) * distance);
					AddLight(lights, spotPos, 0.0f, 32.0f, spotIntensity, spotIntensity * 0.8f);
				}
				break;
			}
			case lightRING:
				// Mostly a bright ring, the small ones a bright disk (size 10 lights nothing in JJ2+)
				if (size == 1) {
					AddLight(lights, pos, 8.0f, 20.0f, 0.25f, 0.09f);
				} else if (size <= 3 && size > 0) {
					AddLight(lights, pos, 6.0f, 36.0f, 0.7f, 0.95f);
				} else if (size > 0 && size != 10) {
					// As measured: sizes 4 and 5 a lit and brightened disk, 6 and 7 a lit disk in a brightening ring, from 8 on a ring
					if (size <= 5) {
						AddLight(lights, pos, 18.0f, 50.0f, 0.61f);
						AddLight(lights, pos, 16.0f, 40.0f, 0.0f, 0.744f);
					} else if (size == 6) {
						// Sizes 6 and 7 light a whole disk, the ring only brightens (size 7 a smaller ring)
						AddLight(lights, pos, 28.0f, 64.0f, 0.7f);
						AddLight(lights, pos, 6.0f, 34.0f, 0.0f, 0.72f, 23.0f);
					} else if (size == 7) {
						AddLight(lights, pos, 26.0f, 70.0f, 0.72f);
						AddLight(lights, pos, 6.0f, 38.0f, 0.0f, 0.55f, 20.0f);
					} else {
						AddLight(lights, pos, 6.0f, 30.0f, 0.475f, 0.6f, 4.25f * size);
					}
				}
				break;
			case lightRING2:
				// A bright ring around a lit disk, the small ones a bright disk
				if (size == 1) {
					AddLight(lights, pos, 8.0f, 20.0f, 0.25f, 0.06f);
				} else if (size <= 5 && size > 0) {
					AddLight(lights, pos, size <= 3 ? 4.0f : 12.0f, size <= 3 ? 34.0f : 40.0f, 0.7f, 0.95f);
				} else if (size > 0) {
					float ringRadius = 3.75f * size;
					AddLight(lights, pos, 6.0f, 26.0f, 0.3f, 0.7f, ringRadius);
					AddLight(lights, pos, ringRadius + 2.0f, ringRadius + 40.0f, 0.55f);
				}
				break;
			case lightPLAYER:
				// The light around a player, dimmer for the small ones
				if (size > 0) {
					float radius = GetLightRadius(size);
					AddLight(lights, pos, radius - 2.0f, radius + 29.0f, std::clamp(0.75f + (size - 11) * 0.025f, 0.3f, 1.0f));
				}
				break;
		}
	}

	namespace
	{
		// What the template of a bullet has in JJ2+ before a script changes it, its animations are in PresetAnimations
		struct PresetBullet
		{
			std::uint8_t EventID;
			float XSpeed, YSpeed, XAcc, YAcc;
			std::uint8_t CounterEnd;
			std::uint8_t LightType;
			// How much the bullet hurts
			std::int32_t AnimSpeed;
			// `var[3]` is the weapon (1 to 9) and `var[6]` what kind of bullet it is (2 fire, 4 laser, 8 powered up), scripts
			// read both (bosses take less damage from some weapons, fire burns what it kills)
			std::int32_t Var3, Var6;
		};

		// As measured in JJ2+, the bullets of the weapons, powered-up ones and the ones of the shields
		constexpr PresetBullet PresetBullets[] = {
			{ aPLAYERBULLET1, 6.0f, 0.0f, 0.125f, 0.0f, 35, lightPOINT2, 1, 1, 0 },
			{ aPLAYERBULLET2, 5.0f, 1.0f, 0.25f, 0.091552734375f, 105, lightPOINT2, 1, 2, 0 },
			{ aPLAYERBULLET3, 6.0f, 0.0f, 0.125f, 0.0f, 35, lightPOINT2, 2, 3, 0 },
			{ aPLAYERBULLET4, 2.0f, 0.0f, 0.25f, 0.00390625f, 140, lightPOINT2, 2, 4, 0 },
			{ aPLAYERBULLET5, 1.0f, 0.0f, 0.1875f, 0.0f, 40, lightPOINT2, 2, 5, 0 },
			{ aPLAYERBULLET6, 4.0f, 0.0f, 0.125f, 0.0f, 35, 0, 1, 6, 2 },
			{ aPLAYERBULLET8, 11.0f, 0.0f, 0.125f, 0.0f, 45, lightPOINT2, 2, 8, 0 },
			{ aPLAYERBULLET9, 4.0f, 0.0f, 0.0f, 0.0f, 35, lightPOINT2, 1, 9, 2 },
			{ aPLAYERBULLETP1, 7.0f, 0.0f, 0.1875f, 0.0f, 30, lightPOINT, 2, 1, 8 },
			{ aPLAYERBULLETP2, 5.0f, 1.0f, 0.25f, 0.091552734375f, 105, lightPOINT2, 2, 2, 8 },
			{ aPLAYERBULLETP3, 7.0f, 0.0f, 0.1875f, 0.0f, 30, lightPOINT2, 2, 3, 8 },
			{ aPLAYERBULLETP4, 1.5f, 0.0f, 0.25f, 0.00390625f, 140, lightPOINT2, 3, 4, 8 },
			{ aPLAYERBULLETP5, 1.5f, 0.0f, 0.1875f, 0.0f, 35, lightPOINT2, 2, 5, 8 },
			{ aPLAYERBULLETP6, 4.0f, 0.0f, 0.125f, 0.0f, 35, 0, 2, 6, 10 },
			{ aPLAYERBULLETP8, 11.0f, 0.0f, 0.25f, 0.0f, 70, lightPOINT, 3, 8, 8 },
			{ aPLAYERBULLETP9, 4.0f, 0.0f, 0.0f, 0.0f, 35, lightPOINT2, 3, 9, 2 },
			{ aPLAYERBULLETC1, 2.0f, 0.0f, 0.125f, 0.0f, 46, lightPOINT2, 3, 6, 2 },
			{ aPLAYERBULLETC2, 2.0f, 0.0f, 0.125f, 0.0f, 46, lightPOINT, 1, 1, 8 },
			{ aPLAYERBULLETC3, 2.0f, 0.0f, 0.125f, 0.0f, 46, lightPOINT, 3, 1, 8 },
			// The beam of the laser shield as JJ2+ has it, which doesn't move by its speed and is gone after 4 ticks (fire, a laser
			// and powered up)
			{ aPLAYERLASER, 16.0f, 0.0f, 4.0f, 0.0f, 3, lightLASERBEAM, 8, 8, 14 }
		};

		// The light other templates have in JJ2+, as measured
		struct PresetLight
		{
			std::uint8_t EventID;
			std::uint8_t LightType;
			std::int8_t Light;
		};

		constexpr PresetLight PresetLights[] = {
			{ aEXPLOSION, lightPOINT, 0 }, { aBIRD, lightPOINT2, 0 }, { aBOMB, lightPOINT2, 0 }, { aTNT, lightPOINT, 0 },
			{ aBIRDCAGE, lightPOINT2, 0 }, { aEXTRALIFE, lightLASER, 0 }, { aSTEADYLIGHT, lightNORMAL, 20 },
			{ aPULZELIGHT, lightNORMAL, 0 }, { aFLICKERLIGHT, lightFLICKER, 0 }
		};

		// The light of an object of a light event by the type in its parameters, as measured in JJ2+
		constexpr std::uint8_t EventLightTypes[] = { lightNORMAL, lightPOINT, lightPOINT2, lightFLICKER, lightBRIGHT, lightLASER, lightRING, lightRING2 };

		// Ticks a bullet freezes what it hits for before a script changes its template, 200 as measured (powered-up unmeasured)
		std::uint8_t GetPresetBulletFreeze(std::uint8_t eventId)
		{
			return (eventId == aPLAYERBULLET3 || eventId == aPLAYERBULLETP3 ? 200 : 0);
		}

		// Gives the template of a bullet what it has in JJ2+, nothing for any other event
		void InitPresetBullet(jjOBJ& preset)
		{
			preset.freeze = GetPresetBulletFreeze(preset.eventID);
			for (const PresetBullet& bullet : PresetBullets) {
				if (bullet.EventID == preset.eventID) {
					preset.xSpeed = bullet.XSpeed;
					preset.ySpeed = bullet.YSpeed;
					preset.xAcc = bullet.XAcc;
					preset.yAcc = bullet.YAcc;
					preset.counterEnd = bullet.CounterEnd;
					preset.lightType = bullet.LightType;
					preset.animSpeed = bullet.AnimSpeed;
					preset.set_var(3, bullet.Var3);
					preset.set_var(6, bullet.Var6);
					break;
				}
			}
			// As measured in JJ2+, the behavior of FIREBALLBULLET reads back as BEHAVIOR::BULLET
			if (preset.eventID == aPLAYERBULLET8 || preset.eventID == aPLAYERBULLETP8) {
				preset.behavior = aBULLET;
			}
		}

		// A projectile an enemy of the game shoots, as JJ2+ has it when a script sees it first - an object of the event
		// BULLET made by the enemy, which the scripts of JJ2+ tell apart by its behavior (to replace it by their own)
		struct EnemyProjectile
		{
			std::uint32_t Behavior;
			std::int8_t State;
			std::uint8_t CounterEnd;
			// Animation of `killAnim`, `mCOUNT` for none
			anim KillSet;
			std::uint8_t KillAnimation;
			// Speed (not along the direction) and acceleration the object has, a speed of 0 keeps the one of the object of the game
			float XSpeed, XAcc;
		};

		const EnemyProjectile* FindEnemyProjectile(Actors::ActorBase& actor)
		{
			// As measured in JJ2+, a banana flies already, the flame of a dragon is new
			static constexpr EnemyProjectile Banana = { BehaviorMonkeyBullet, sFLY, 35, mMONKEY, 1, 0.0f, 0.0f };
			static constexpr EnemyProjectile Fire = { aPLAYERBULLET6, sSTART, 35, mCOUNT, 0, 2.0f, 0.125f };
			// The spit of a hatter is a BULLET as measured in the original (scripts replace it by their own hats)
			static constexpr EnemyProjectile Spit = { aBULLET, sSTART, 35, mAMMO, 80, 2.0f, 0.125f };
			if (runtime_cast<Actors::Enemies::Monkey::Banana>(&actor) != nullptr) {
				return &Banana;
			}
			if (runtime_cast<Actors::Enemies::Dragon::Fire>(&actor) != nullptr) {
				return &Fire;
			}
			if (Actors::Enemies::MadderHatter::IsBulletSpit(&actor)) {
				return &Spit;
			}
			return nullptr;
		}
	}

	bool DoesObjectTouch(LevelScriptLoader* levelScripts, const jjOBJ& obj, const AABBf& box)
	{
		// By the pixels of the frame the object shows, flipped as it's drawn (see ScriptObjectHost::DrawFrame())
		Recti frameRect, bounds;
		if (obj.curFrame == 0 || !levelScripts->GetAnimationTables().GetFrameBounds(obj.curFrame, frameRect, bounds)) {
			return false;
		}
		float left = (obj.direction < 0 ? float(-bounds.X - bounds.W) : float(bounds.X));
		AABBf objectBox(obj.xPos + left, obj.yPos + float(bounds.Y), obj.xPos + left + float(bounds.W), obj.yPos + float(bounds.Y + bounds.H));
		return objectBox.Overlaps(box);
	}

	bool DoesObjectTouchPlayer(LevelScriptLoader* levelScripts, const jjOBJ& obj, Actors::Player& player, bool wholeFrame)
	{
		// Pixel by pixel, the frame the player shows against the frame of the object, as measured in JJ2+ (a falling player
		// touches a pole 18 px to the side by the hands, a ring only 12 px by the body)
		auto& tables = levelScripts->GetAnimationTables();
		jjPLAYER* p = levelScripts->GetPlayerBackingStore(&player);
		std::uint32_t playerFrame = (p != nullptr ? p->get_curFrame() : 0);
		Recti frameRect, bounds;
		if (obj.curFrame == 0 || !tables.GetFrameBounds(obj.curFrame, frameRect, bounds)) {
			return false;
		}
		if (playerFrame == 0 || !tables.GetFrameBounds(playerFrame, frameRect, bounds)) {
			return DoesObjectTouch(levelScripts, obj, GetLegacyPlayerBox(player));
		}
		jjANIMFRAME* objectFrame = tables.GetFrame(obj.curFrame);
		jjANIMFRAME* ownFrame = tables.GetFrame(playerFrame);
		bool hit = false;
		if (objectFrame != nullptr && ownFrame != nullptr) {
			// Only the pixels in a box around the player count, it ends 3 px above the bottom of the frame (measured: falling
			// 9 px below the hot spot, standing 17 px)
			Vector2f pos = player.GetPos();
			std::int32_t x = std::int32_t(pos.X), y = std::int32_t(pos.Y);
			std::int32_t bottom = std::int32_t(ownFrame->hotSpotY) + std::int32_t(ownFrame->height) - 4;
			Recti clip(x - (player.IsFacingLeft() ? 18 : 17), y - 14, 36, std::max<std::int32_t>(bottom + 15, 1));
			// A pickup by the whole frame (measured: a skull collected 42 px to the side, where the box ends 18 px off)
			hit = tables.DoFramesCollide(*objectFrame, std::int32_t(obj.xPos), std::int32_t(obj.yPos), obj.direction,
				*ownFrame, x, y, player.IsFacingLeft() ? -1 : 1, true, wholeFrame ? nullptr : &clip);
		}
		if (objectFrame != nullptr) {
			objectFrame->Release();
		}
		if (ownFrame != nullptr) {
			ownFrame->Release();
		}
		return hit;
	}

	bool GetSolidObjectBox(LevelScriptLoader* levelScripts, const jjOBJ& obj, AABBf& box)
	{
		// As measured in JJ2+: as wide as the frame about the object whatever its hotspot, players stop 16.375 px off it (6.375 px
		// more than the hitbox of the game is wide), and its top 2.5 px below the top of the frame
		constexpr float PlayerReach = 6.375f;
		constexpr float TopOffset = 2.5f;
		Recti frameRect; Vector2i coldSpot;
		if (obj.curFrame == 0 || !levelScripts->GetAnimationTables().GetFrameSpots(obj.curFrame, frameRect, coldSpot) || frameRect.W <= 0) {
			return false;
		}
		float halfWidth = float(frameRect.W) * 0.5f + PlayerReach;
		box = AABBf(obj.xPos - halfWidth, obj.yPos + float(frameRect.Y) + TopOffset, obj.xPos + halfWidth, obj.yPos + float(frameRect.Y + frameRect.H));
		return true;
	}

	namespace
	{
		// HANDLING::ENEMYBULLET of an object the game doesn't hurt with, as ScriptLegacyObject::HitPlayers()
		void HitPlayersAsEnemyBullet(LevelScriptLoader* levelScripts, jjOBJ& obj, Actors::ActorBase& actor)
		{
			constexpr std::uint32_t HandlingEnemyBullet = 2;
			if (obj.get_playerHandling() != HandlingEnemyBullet || obj.state == sEXPLODE || obj.state == sKILL ||
				actor.GetState(Actors::ActorState::IsDestroyed) ||
				(runtime_cast<Actors::Collectibles::CollectibleBase>(&actor) == nullptr && runtime_cast<ScriptEventObject>(&actor) == nullptr)) {
				return;
			}
			for (Actors::Player* player : levelScripts->GetPlayers()) {
				// By the pixels of both frames as in JJ2+, as the behavior's own test does (see ScriptLegacyObject::HitPlayers())
				if (player->GetHealth() <= 0 || player->IsFrozen() || !DoesObjectTouchPlayer(levelScripts, obj, *player)) {
					continue;
				}
				if (!player->IsInvulnerable()) {
					player->TakeDamage(std::max<std::int32_t>(obj.animSpeed, 1), 4.0f * (player->GetPos().X > obj.xPos ? 1.0f : -1.0f));
				}
				obj.state = sEXPLODE;
				break;
			}
		}
	}

	ScriptObjectHost::ScriptObjectHost(LevelScriptLoader* levelScripts, jjOBJ* obj, Actors::ActorBase* actor)
		: _levelScripts(levelScripts), _obj(obj), _actor(actor), _timeMult(1.0f), _nextTick(-1), _boundsFrame(0), _drawn(true),
			_drawFrame(false), _ranOwnBehavior(false), _isRunningOwnBehavior(false), _hasFrameHitbox(false), _heldInPlace(false),
			_breaking(false), _ownsLights(actor->GetState(Actors::ActorState::Illuminated))
	{
		_obj->AddRef();
		_obj->_host = this;
		_nativeSolid = actor->GetState(Actors::ActorState::IsSolidObject);
		// The masks of vines are solid to the enemies of JJ2+
		if (runtime_cast<Actors::Enemies::EnemyBase>(actor) != nullptr) {
			actor->SetState(Actors::ActorState::CollideWithSuspendTiles, true);
		}
	}

	ScriptObjectHost::~ScriptObjectHost()
	{
		// The object is gone, or the script is, the view stays as the object left it
		_obj->_host = nullptr;
		_obj->Release();
	}

	void ScriptObjectHost::OnUpdate(Actors::ActorBase* actor, float timeMult)
	{
		// The behaviors of JJ2+ count in ticks, 70 of them in a second whatever the frame rate is - in a frame without a tick
		// the object stays as the last one left it, and drawn so (see LevelScriptLoader::OnLevelUpdate()), a few ticks are
		// caught up after a slow frame
		constexpr std::int32_t MaxTicksPerFrame = 4;
		if (_ranOwnBehavior && !_breaking) {
			if (auto* platform = runtime_cast<Actors::Solid::MovingPlatform>(actor)) {
				// A behavior moving the point a platform hangs from in every tick (one hung from another) moves it
				// on between the ticks as much as in the last one, the platform and who stands on it would stutter at more frames
				// than ticks otherwise - for a tick at most, the next one puts it where the behavior wants it
				constexpr float TickTime = 60.0f / 70.0f;
				Actors::ActorBase* creator = (_hangsFromCreator ? GetCreatorPlatform() : nullptr);
				if (creator != nullptr) {
					// Hung where the platform it was made by is, it hangs there in every frame - that one moves by whole pixels,
					// unevenly from tick to tick, and moving on by the last step went back and forth by a pixel (with platforms
					// hung from each other, the player standing on them shook)
					platform->SetOriginPos(creator->GetPos());
				} else if (_originStep != Vector2f::Zero && _originStepTime < TickTime) {
					float time = std::min(timeMult, TickTime - _originStepTime);
					platform->SetOriginPos(platform->GetOriginPos() + _originStep * (time / TickTime));
					_originStepTime += time;
				}
				// A platform moves in every frame as the game moves it, a player standing on it would be carried by the ticks
				// otherwise (see RunOwnBehavior())
				actor->OnUpdate(timeMult);
			}
		}
		std::int32_t currentTick = _levelScripts->GetGameTick();
		if (_nextTick < 0 || currentTick - _nextTick >= MaxTicksPerFrame) {
			_nextTick = currentTick;
		}
		if (_nextTick > currentTick) {
			return;
		}
		if (_breaking) {
			// The object of the script runs and draws on its own until the object of the game is gone (see OnPerish())
			_drawn = false;
			return;
		}
		// What the scripts draw for it in its last tick goes to the clients of an online game too
		LevelScriptLoader::ObjectDrawList* previousDraws = _levelScripts->BeginObjectDraws(actor);
		std::int32_t scriptTick = _levelScripts->_scriptTick;
		WorldDrawCounts drawCounts = _levelScripts->GetWorldDrawCounts();
		while (_nextTick <= currentTick) {
			// Each one has its own number, also if a frame has a few of them (scripts do something in every n-th tick)
			_levelScripts->_scriptTick = _nextTick;
			_nextTick++;
			_levelScripts->RestartObjectDraws(drawCounts);
			bool goesOn = UpdateTick(actor);
			_levelScripts->_scriptTick = scriptTick;
			if (!goesOn) {
				_levelScripts->EndObjectDraws(actor, previousDraws);
				return;
			}
		}
		// Drawn as the last tick left it
		FinishTicks();
		_levelScripts->EndObjectDraws(actor, previousDraws);
	}

	void ScriptObjectHost::RunFirstTick()
	{
		if (_nextTick >= 0 || _breaking) {
			return;
		}
		// The tick it's made in is done, its first update waits for the next one
		_nextTick = _levelScripts->GetGameTick() + 1;
		LevelScriptLoader::ObjectDrawList* previousDraws = _levelScripts->BeginObjectDraws(_actor);
		if (UpdateTick(_actor, true)) {
			FinishTicks();
		}
		_levelScripts->EndObjectDraws(_actor, previousDraws);
	}

	void ScriptObjectHost::ResumeAtTick(std::int32_t tick)
	{
		if (_nextTick < 0) {
			_nextTick = tick;
		}
	}

	bool ScriptObjectHost::UpdateTick(Actors::ActorBase* actor, bool firstTick)
	{
		// What the object of the game does in a tick, its time is in units of the 60 frames in a second
		_timeMult = 60.0f / 70.0f;
		_drawn = false;
		_drawFrame = false;
		_ranOwnBehavior = false;
		// JJ2 counts it down for every object, the behaviors only set it
		if (_obj->justHit > 0) {
			_obj->justHit--;
		}

		// What a script changed since, also in the behavior of another object (a series of gems moves its gems), goes
		// to the object of the game first; the frame changes only when the behavior of the game runs (see RunOwnBehavior()) -
		// a behavior of the script sees `STATE::KILL` another one gave it first (puppets break into pieces then)
		bool hasScriptBehavior = (_obj->behavior.function != nullptr || _obj->behavior.object != nullptr);
		PushToActor(*_obj, *actor, hasScriptBehavior);
		PullFromActor(_levelScripts, *_obj, *actor, false);
		if (!firstTick && (actor->GetState() & (Actors::ActorState::IsCreatedFromEventMap | Actors::ActorState::IsFromGenerator)) == Actors::ActorState::None &&
			IsOutOfActivationRange(_levelScripts, *_obj)) {
			// No event spawned it, so the distance from the players tells it to go (see OnTileDeactivated())
			_obj->state = sDEACTIVATE;
			_obj->_synced.State = sDEACTIVATE;
		}
		// The players collide with it before its behavior runs, as in JJ2+ (a ring of fire throws them the way it aimed before),
		// but not in the call jjAddObject() makes (an apple a script made on the player and moved away isn't collected)
		if (!firstTick) {
			TouchPlayersByBox();
			if (!TouchPlayersAsPickup()) {
				return false;
			}
		}
		std::int8_t previousState = _obj->state;

		// A copy keeps the behavior alive while it runs, it may replace itself
		Vector2f origin(_obj->xOrg, _obj->yOrg);
		jjBEHAVIOR behavior = _obj->behavior;
		if (!CallScriptBehavior(_levelScripts, *_obj, behavior)) {
			// The script gave the object a behavior of the game again
			if (behavior.behaviorId == aUNKNOWN) {
				// BEHAVIOR::INACTIVE
				Delete();
				return false;
			}
			if (_obj->state == sDEACTIVATE) {
				// Every behavior of the game deactivates an object told to
				Deactivate();
				return false;
			}
			if (RunBulletBehavior(behavior.behaviorId, true)) {
				// A bullet a script fires is moved only by the behaviors (lasers get it from theirs)
			} else if (behavior.behaviorId == aEXPLOSION || behavior.behaviorId == BehaviorExplosion2) {
				// What ends a collected pickup and the like, as the game ends its own
				Actors::Explosion::Create(actor->_levelHandler, Vector3i(std::int32_t(_obj->xPos + PositionOffset),
					std::int32_t(_obj->yPos + PositionOffset), actor->_renderer.GetLayer()),
					behavior.behaviorId == aEXPLOSION ? Actors::Explosion::Type::Small : Actors::Explosion::Type::Generator);
				Delete();
				return false;
			} else if (behavior.behaviorId == BehaviorWalkingEnemy) {
				// Food a script made a walking clown walks, not as the pickup of the game
				_obj->RunWalkingEnemy(_levelScripts, false);
				_drawn = true;
			} else {
				RunOwnBehavior(true);
			}
		}

		// The game doesn't count `age` itself, the behaviors do and scripts use it for anything
		UpdateSkin(*_obj);
		_originStep = Vector2f(_obj->xOrg, _obj->yOrg) - origin;
		_originStepTime = 0.0f;
		if (Actors::ActorBase* creator = GetCreatorPlatform()) {
			jjOBJ* creatorView = _levelScripts->GetObjectView(creator);
			_hangsFromCreator = (creatorView != nullptr && creatorView->xPos == _obj->xOrg && creatorView->yPos == _obj->yOrg);
		} else {
			_hangsFromCreator = false;
		}
		if (_obj->behavior.function == nullptr && _obj->behavior.object == nullptr && _obj->behavior.behaviorId == BehaviorWalkingEnemy &&
			!_obj->_movedByBehavior) {
			// Given to it now, it walks from where the script left it (clowns)
			FollowScriptMovement();
		}
		// Another animation stands by another coldspot, the object stays where the behavior left it
		float skinOffsetY = GetSkinOffsetY(_levelScripts, *_obj, *actor);
		if (skinOffsetY != _obj->_synced.SkinOffsetY) {
			_obj->_synced.SkinOffsetY = skinOffsetY;
			_obj->_synced.YPos = _obj->yPos + 1.0f;
		}
		// A behavior of a script keeps an object in STATE::KILL alive until it deletes it, as measured in JJ2+ (a boss counts
		// down its death), only a behavior of the game it ran ends it
		bool keepsKilled = ((_obj->behavior.function != nullptr || _obj->behavior.object != nullptr) && !_ranOwnBehavior);
		PushToActor(*_obj, *actor, keepsKilled);
		if (_solidTick != INT32_MIN && _solidTick < _nextTick - 1) {
			// The behavior doesn't make it solid any more (see BeSolid())
			_solidTick = INT32_MIN;
			if (!_nativeSolid && _platformTick == NoPlatform) {
				actor->SetState(Actors::ActorState::IsSolidObject, false);
			}
		}
		if (_nativeSolid && (_obj->behavior.function != nullptr || _obj->behavior.object != nullptr)) {
			// A solid object of the game is solid under a behavior of a script only while the behavior of the game runs or the
			// script makes it so, as in JJ2+ (monsters made of monitors aren't something to stand on)
			actor->SetState(Actors::ActorState::IsSolidObject, _ranOwnBehavior || _solidTick != INT32_MIN || _platformTick != NoPlatform);
		}
		UpdateFrameHitbox(*actor);
		// Moved up since the last tick by anything, the players on it go along
		if (_solidTick != INT32_MIN && _liftValid && actor->_pos.Y < _liftY) {
			LiftStandingPlayers(_levelScripts, _liftBox, actor->_pos.Y - _liftY);
		}
		_liftValid = (_solidTick != INT32_MIN);
		_liftBox = actor->AABBInner;
		_liftY = actor->_pos.Y;
		if (_obj->_replica) {
			// The bullet of the player of this client tells the server what it hit
			_levelScripts->ReportBulletHits(actor);
		} else {
			if (!_obj->_clientHits) {
				CollideByFrame();
			}
			HitPlayersByFrame();
			HitScenery(previousState);
			HitPlayersAsEnemyBullet(_levelScripts, *_obj, *actor);
		}
		return true;
	}

	void ScriptObjectHost::HitScenery(std::int8_t previousState)
	{
		// A shot of the game breaks scenery itself as it moves, not while a behavior of the script moves it (a sword)
		auto* shot = runtime_cast<Actors::Weapons::ShotBase>(_actor);
		if (shot == nullptr || _ranOwnBehavior || previousState == sEXPLODE || previousState == sKILL ||
			_obj->get_playerHandling() != hPLAYERBULLET || _actor->GetState(Actors::ActorState::IsDestroyed) ||
			(!_obj->_scriptedBullet && _obj->behavior.function == nullptr && _obj->behavior.object == nullptr)) {
			return;
		}
		bool goesThrough = ((_obj->get_var(6) & 16) != 0);
		if (BreakScenery(_levelScripts, *_actor, *_obj, shot->GetWeaponType(), std::max<std::int32_t>(shot->GetStrength(), 1),
				goesThrough ? &_hitSceneryTiles : nullptr) && !goesThrough && _obj->state != sEXPLODE) {
			_obj->state = sEXPLODE;
			_obj->counter = 1;
		}
	}

	bool ScriptObjectHost::BreakScenery(LevelScriptLoader* levelScripts, Actors::ActorBase& actor, const jjOBJ& bullet, WeaponType weaponType,
		std::int32_t strength, SmallVectorImpl<std::int32_t>* hitTiles)
	{
		auto* tileMap = actor._levelHandler->TileMap();
		if (tileMap == nullptr) {
			return false;
		}

		AABBf box(bullet.xPos, bullet.yPos, bullet.xPos + 1.0f, bullet.yPos + 1.0f);
		Recti frameRect, bounds;
		if (bullet.curFrame != 0 && levelScripts->GetAnimationTables().GetFrameBounds(bullet.curFrame, frameRect, bounds) && bounds.W > 0 && bounds.H > 0) {
			float left = (bullet.direction < 0 ? float(-bounds.X - bounds.W) : float(bounds.X));
			box = AABBf(bullet.xPos + left, bullet.yPos + float(bounds.Y), bullet.xPos + left + float(bounds.W), bullet.yPos + float(bounds.Y + bounds.H));
		}

		std::int32_t number = bullet._vars[3];
		if (number >= 1 && number <= 9) {
			weaponType = WeaponType(number - 1);
		}
		if (weaponType == WeaponType::Unknown || (weaponType == WeaponType::Freezer && bullet.freeze == 0)) {
			weaponType = WeaponType::Blaster;
		}

		constexpr std::int32_t TileSize = Tiles::TileSet::DefaultTileSize;
		std::int32_t x1 = std::max<std::int32_t>(std::int32_t(box.L), 0) / TileSize;
		std::int32_t y1 = std::max<std::int32_t>(std::int32_t(box.T), 0) / TileSize;
		std::int32_t x2 = std::max<std::int32_t>(std::int32_t(box.R), 0) / TileSize;
		std::int32_t y2 = std::max<std::int32_t>(std::int32_t(box.B), 0) / TileSize;
		bool broke = false;
		for (std::int32_t y = y1; y <= y2; y++) {
			for (std::int32_t x = x1; x <= x2; x++) {
				std::int32_t index = (y << 16) | x;
				if (hitTiles != nullptr && std::find(hitTiles->begin(), hitTiles->end(), index) != hitTiles->end()) {
					continue;
				}
				AABBf part(std::max(box.L, float(x * TileSize)), std::max(box.T, float(y * TileSize)),
					std::min(box.R, float((x + 1) * TileSize - 1)), std::min(box.B, float((y + 1) * TileSize - 1)));
				Tiles::TileCollisionParams params = { Tiles::TileDestructType::Weapon | Tiles::TileDestructType::IgnoreSolidTiles, false, weaponType, strength };
				tileMap->IsTileEmpty(part, params);
				if (params.TilesDestroyed > 0) {
					broke = true;
					if (hitTiles != nullptr) {
						hitTiles->push_back(index);
					}
				}
			}
		}
		return broke;
	}

	bool ScriptObjectHost::CollidesByFrame() const
	{
		return (!_collidingByFrame && _obj->curFrame != 0 && _obj->get_playerHandling() == hPLAYERBULLET && _obj->state != sEXPLODE &&
			(_obj->behavior.function != nullptr || _obj->behavior.object != nullptr) &&
			runtime_cast<Actors::Weapons::ShotBase>(_actor) != nullptr);
	}

	bool ScriptObjectHost::TouchesPlayersByBox() const
	{
		Recti frameRect, bounds;
		return (_obj->_scriptedCollisions && _obj->_playerHandlingSet && _obj->_playerHandling == hSPECIAL && _obj->curFrame != 0 &&
			_levelScripts->GetAnimationTables().GetFrameBounds(_obj->curFrame, frameRect, bounds));
	}

	void ScriptObjectHost::TouchPlayersByBox()
	{
		// By the pixels of its frame against the box JJ2+ touches objects by, the one jjPLAYER::doesCollide() checks - the hitbox
		// of the game is narrower, a pole a player touched was let go of at once (see GetLegacyPlayerBox())
		if (!TouchesPlayersByBox() || _actor->GetState(Actors::ActorState::IsDestroyed)) {
			return;
		}
		for (Actors::Player* player : _levelScripts->GetPlayers()) {
			if (player->GetHealth() <= 0 || !DoesObjectTouchPlayer(_levelScripts, *_obj, *player)) {
				continue;
			}
			jjPLAYER* p = _levelScripts->GetPlayerBackingStore(player);
			_obj->_touchTick = _levelScripts->GetRunningTick();
			CallObjectHit(_levelScripts, *_obj, nullptr, p, GetTouchForce(_levelScripts, *_obj, *player));
		}
	}

	std::int32_t ScriptObjectHost::GetTouchForce(LevelScriptLoader* levelScripts, jjOBJ& obj, Actors::Player& player)
	{
		// As the original game: 1 for a sugar rush or a buttstomp past its start (measured in JJ2+, only its first touch, it ends a
		// frame after landing on a solid object here), -1 for the other special moves (uppercut, sidekick), -101 for running into
		// the object frozen, 0 otherwise - see jjPLAYER::getObjectHitForce()
		auto move = player.GetSpecialMove();
		if (player.HasSugarRush()) {
			return 1;
		}
		if (move == Actors::Player::SpecialMoveType::Buttstomp) {
			if (player.IsButtstompStarting()) {
				return 0;
			}
			bool first = !levelScripts->IsRecentTick(obj._stompTouchTick);
			obj._stompTouchTick = levelScripts->GetRunningTick();
			return (first ? 1 : 0);
		}
		if (move != Actors::Player::SpecialMoveType::None) {
			return -1;
		}
		std::shared_ptr<Actors::ActorBase> actor = obj._actor.lock();
		return (actor != nullptr && player.IsRammingFrozen(actor.get()) ? -101 : 0);
	}

	bool ScriptObjectHost::TouchPlayersAsPickup()
	{
		// As measured in JJ2+: by the pixels of the player's frame against its own, in the tick it's made in before its behavior
		// runs (with the handling of its template then - a pickup of a script is collected as the game's)
		jjOBJ& obj = *_obj;
		bool isCollectible = (runtime_cast<Actors::Collectibles::CollectibleBase>(_actor) != nullptr);
		std::uint32_t handling = (obj._playerHandlingSet ? ResolveSetPlayerHandling(obj._playerHandling) : (isCollectible || GetDefaultPlayerHandling(obj.eventID) == hPICKUP ? hPICKUP : hSPECIAL));
		if (handling != hPICKUP || obj.curFrame == 0 || _actor->GetState(Actors::ActorState::IsDestroyed)) {
			return true;
		}
		for (Actors::Player* player : _levelScripts->GetPlayers()) {
			if (player->GetHealth() <= 0 || !DoesObjectTouchPlayer(_levelScripts, obj, *player, true)) {
				continue;
			}
			if (obj._scriptedCollisions) {
				CallObjectHit(_levelScripts, obj, nullptr, _levelScripts->GetPlayerBackingStore(player), 0);
			} else if (isCollectible && !static_cast<Actors::ActorBase*>(player)->OnHandleCollision(_actor)) {
				_actor->OnHandleCollision(player);
			}
			if (_actor->GetState(Actors::ActorState::IsDestroyed)) {
				return false;
			}
		}
		return true;
	}

	void ScriptObjectHost::TouchPlayers(LevelScriptLoader* levelScripts, jjOBJ& obj)
	{
		// A special object is told of a touch by the force of it, a pickup by 0, as measured in JJ2+
		std::uint32_t handling = (obj._playerHandlingSet ? ResolveSetPlayerHandling(obj._playerHandling) : GetDefaultPlayerHandling(obj.eventID));
		if (!obj._scriptedCollisions || (handling != hSPECIAL && handling != hPICKUP) || obj.curFrame == 0) {
			return;
		}
		for (Actors::Player* player : levelScripts->GetPlayers()) {
			if (player->GetHealth() <= 0 || !DoesObjectTouchPlayer(levelScripts, obj, *player)) {
				continue;
			}
			jjPLAYER* p = levelScripts->GetPlayerBackingStore(player);
			std::int32_t force = (handling == hSPECIAL ? GetTouchForce(levelScripts, obj, *player) : 0);
			obj._touchTick = levelScripts->GetRunningTick();
			CallObjectHit(levelScripts, obj, nullptr, p, force);
		}
	}

	void ScriptObjectHost::TouchStandingPlayer(LevelScriptLoader* levelScripts, jjOBJ& obj, Actors::Player& player)
	{
		std::uint32_t handling = (obj._playerHandlingSet ? ResolveSetPlayerHandling(obj._playerHandling) : GetDefaultPlayerHandling(obj.eventID));
		std::int32_t tick = levelScripts->GetRunningTick();
		if (!obj._scriptedCollisions || (handling != hSPECIAL && handling != hPICKUP) || obj._touchTick == tick || player.GetHealth() <= 0) {
			return;
		}
		obj._touchTick = tick;
		std::int32_t force = (handling == hSPECIAL ? GetTouchForce(levelScripts, obj, player) : 0);
		CallObjectHit(levelScripts, obj, nullptr, levelScripts->GetPlayerBackingStore(&player), force);
	}

	void ScriptObjectHost::CollideByFrame()
	{
		if (!CollidesByFrame() || _actor->GetState(Actors::ActorState::IsDestroyed) || !UpdateFrameBounds()) {
			return;
		}

		// The frame of an object reaches out of its hitbox, the ones near enough are found by their hitboxes first
		constexpr float Reach = 64.0f;
		const Recti& bounds = _pixelBounds;
		float left = _obj->xPos + PositionOffset + (_obj->direction < 0 ? float(-bounds.X - bounds.W) : float(bounds.X));
		float top = _obj->yPos + PositionOffset + float(bounds.Y);
		AABBf box(left - Reach, top - Reach, left + float(bounds.W) + Reach, top + float(bounds.H) + Reach);
		SmallVector<Actors::ActorBase*, 8> nearby;
		_actor->_levelHandler->FindCollisionActorsByAABB(_actor, box, [&nearby](Actors::ActorBase* other) {
			if (runtime_cast<Actors::Player>(other) == nullptr && runtime_cast<Actors::Weapons::ShotBase>(other) == nullptr) {
				nearby.push_back(other);
			}
			return true;
		});
		if (nearby.empty()) {
			return;
		}

		auto& tables = _levelScripts->GetAnimationTables();
		jjANIMFRAME* frame = tables.GetFrame(_obj->curFrame);
		if (frame == nullptr) {
			return;
		}
		// As JJ2 has bullets hit objects, by any pixel of the two frames, the game decides what the hit does then
		for (Actors::ActorBase* other : nearby) {
			jjOBJ* target = _levelScripts->GetObjectView(other);
			if (target == nullptr || target->curFrame == 0 || other->GetState(Actors::ActorState::IsDestroyed)) {
				continue;
			}
			// Bullets hit only enemies and special objects in JJ2, they go through pickups, particles, explosions, other bullets and
			// the rest (a pickup of the game would stop the sword here), as the player collides with them
			std::uint32_t handling = (target->_playerHandlingSet ? target->_playerHandling
				: (runtime_cast<Actors::Collectibles::CollectibleBase>(other) != nullptr ? hPICKUP : GetDefaultPlayerHandling(target->eventID)));
			if (handling != 0 && handling != hSPECIAL) {
				continue;
			}
			jjANIMFRAME* targetFrame = tables.GetFrame(target->curFrame);
			if (targetFrame == nullptr) {
				continue;
			}
			bool hit = tables.DoFramesCollide(*frame, std::int32_t(_obj->xPos), std::int32_t(_obj->yPos), _obj->direction,
				*targetFrame, std::int32_t(target->xPos), std::int32_t(target->yPos), target->direction, true);
			targetFrame->Release();
			if (!hit) {
				continue;
			}
			HitByFrame(other);
			if (_actor->GetState(Actors::ActorState::IsDestroyed)) {
				break;
			}
		}
		frame->Release();
	}

	void ScriptObjectHost::HitPlayersByFrame()
	{
#if defined(WITH_MULTIPLAYER)
		// The game hurts the players of others by bullets only on the server, natural collisions with a bullet the script moves
		// are swallowed (see OnCollision()) and the server's copy of a bullet of a client has none
		auto* shot = runtime_cast<Actors::Weapons::ShotBase>(_actor);
		if (shot == nullptr || !_obj->_scriptedBullet || _obj->curFrame == 0 || _obj->get_playerHandling() != hPLAYERBULLET ||
			_obj->state == sEXPLODE || _obj->state == sKILL || _actor->GetState(Actors::ActorState::IsDestroyed) || _actor->GetHealth() <= 0) {
			return;
		}
		auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_actor->_levelHandler);
		if (mpHandler == nullptr || !mpHandler->IsServer()) {
			return;
		}
		Actors::Player* owner = shot->GetOwner();
		for (Actors::Player* player : _levelScripts->GetPlayers()) {
			// By the pixels of both frames, as any object touches a player (see DoesObjectTouchPlayer())
			if (player == owner || player->GetHealth() <= 0 || player->GetState(Actors::ActorState::IsDestroyed) ||
				!DoesObjectTouchPlayer(_levelScripts, *_obj, *player, false)) {
				continue;
			}
			// The player hurt ends the bullet as any other hit (see OnPerish()), a teammate isn't hit and the bullet flies on
			_collidingByFrame = true;
			static_cast<Actors::ActorBase*>(player)->OnHandleCollision(_actor);
			_collidingByFrame = false;
			if (_obj->state == sEXPLODE || _obj->state == sKILL || _actor->GetState(Actors::ActorState::IsDestroyed) || _actor->GetHealth() <= 0) {
				_levelScripts->OnBulletHitPlayer(_actor);
				break;
			}
		}
#endif
	}

	bool ScriptObjectHost::HitByFrame(Actors::ActorBase* other)
	{
		if (!CollidesByFrame()) {
			return false;
		}
		// A bullet with `var[6] & 16` goes through what it hits (a sword)
		bool goesThrough = ((_obj->get_var(6) & 16) != 0);
		_collidingByFrame = true;
		if (!Actors::ActorBase::HandleCollisionByOverride(other, _actor)) {
			if (!other->OnHandleCollision(_actor) && !goesThrough) {
				_actor->OnHandleCollision(other);
			}
		}
		_collidingByFrame = false;
		return true;
	}

	void ScriptObjectHost::FinishTicks()
	{
		if (runtime_cast<Actors::Environment::SwingingVine>(_actor) != nullptr) {
			// See DrawVine()
			return;
		}
		if (_drawn || _drawFrame) {
			// A frame of an animation a script gave the object, or one it chose, is drawn as it is, the object of the game
			// draws itself otherwise (its frame is the same then)
			bool ownFrame = (_obj->_skinAnim > 0 || _obj->curFrame != _obj->_synced.CurFrame || _obj->_synced.NativeAnim == 0 ||
				_obj->_synced.LongerAnim);
			std::uint32_t frameCount, firstFrame;
			bool blankSkin = (!_drawFrame && _obj->_skinAnim > 0 && (!_levelScripts->GetAnimationTables().GetAnimationFrames(
				std::uint32_t(_obj->_skinAnim), frameCount, firstFrame) || frameCount == 0));
			if (ownFrame && _obj->curFrame != 0 && !blankSkin) {
				// Where it floats, as the object of the game draws a pickup
				DrawFrame(_levelScripts, *_obj, _actor->_pos.Y - GetRestingY(*_actor));
				_drawn = false;
			} else {
				// An animation of a script without frames draws nothing (`curAnim = 1` is blank in JJ2+, scripts hide the
				// joint of a double platform so)
				_drawn = !(ownFrame && _obj->_skinAnim > 0);
			}
			if (auto* platform = runtime_cast<Actors::Solid::MovingPlatform>(_actor)) {
				// The chain is drawn by the game, the platform only if the frame is its own
				platform->SetBodyHidden(!_drawn);
				_drawn = true;
			}
		}
	}

	bool ScriptObjectHost::IsDrawn() const
	{
		return _drawn;
	}

	bool ScriptObjectHost::HasUpdated() const
	{
		return (_nextTick >= 0);
	}

	void ScriptObjectHost::ApplyCausesRicochet(LevelScriptLoader* levelScripts, Actors::ActorBase* actor, Actors::Weapons::ShotBase* shot, jjOBJ* bullet)
	{
		// As JJ2+ does before anything else is done with the bullet: one that's neither fire nor a laser ricochets off the
		// object, fire ends on it and a laser goes through - then it's handled as usual (a retracted spike ball is told of it)
		if (bullet == nullptr) {
			bullet = levelScripts->GetObjectView(shot);
		}
		std::int32_t flags = (bullet != nullptr ? bullet->get_var(6) : (shot->GetKillEffect() == Actors::ParticleDebrisEffect::Fire ? 0x02 : 0));
		if ((flags & 0x06) == 0) {
			shot->TriggerRicochet(actor);
		} else if ((flags & 0x04) == 0) {
			shot->DecreaseHealth(INT32_MAX);
		}
	}

	bool ScriptObjectHost::OnCollision(Actors::ActorBase* actor, Actors::ActorBase* other)
	{
		jjOBJ& obj = *_obj;
		auto* player = runtime_cast<Actors::Player>(other);
		auto* shot = (player == nullptr ? runtime_cast<Actors::Weapons::ShotBase>(other) : nullptr);
		if (_collidingByFrame) {
			// The bullet hits what its frame touches, the game handles it as the hit of any bullet (see HitByFrame())
			return false;
		}
		if (CollidesByFrame()) {
			// See CollideByFrame()
			return true;
		}
		if (shot != nullptr) {
			jjOBJ* bullet = _levelScripts->GetObjectView(shot);
			if (bullet != nullptr && bullet->_host != nullptr && bullet->_host->CollidesByFrame()) {
				return true;
			}
		}
		if (player == nullptr && shot == nullptr) {
			auto* tnt = runtime_cast<Actors::Weapons::TNT>(other);
			if (tnt == nullptr || !tnt->IsExploded()) {
				// Under a behavior of the script the object does to others only what the behavior does, as in JJ2+ (a shell a script
				// made a bomb doesn't knock the enemy it's born in over, which would leave the shell of that enemy too)
				return ((obj.behavior.function != nullptr || obj.behavior.object != nullptr) && !_ranOwnBehavior);
			}
			if (_lastBlast.lock().get() == tnt) {
				// A blast hits once, the TNT still touching it afterwards doesn't
				return true;
			}
			_lastBlast = tnt->shared_from_this();
			// The blast of TNT, as JJ2+ has it: an object a script made unblastable ignores it, one that isn't there for
			// collisions too, a special object with `scriptedCollisions` is told of it with the TNT as the bullet
			std::uint32_t handling = (obj._playerHandlingSet ? ResolveSetPlayerHandling(obj._playerHandling) : GetDefaultPlayerHandling(obj.eventID));
			if (!obj._blastable || (obj._playerHandlingSet && (handling == hPARTICLE || handling == hDYING || handling == hSPECIALDONE))) {
				return true;
			}
			if (obj._scriptedCollisions && obj._playerHandlingSet && handling == hSPECIAL) {
				std::int32_t damage = tnt->GetBlastDamage(actor->GetPos());
				if (damage > 0) {
					Actors::Player* owner = tnt->GetOwner();
					CallObjectHit(_levelScripts, obj, _levelScripts->GetObjectView(tnt), owner != nullptr ? _levelScripts->GetPlayerBackingStore(owner) : nullptr, damage);
				}
				return true;
			}
			return false;
		}
		if (player != nullptr && runtime_cast<Actors::Environment::BonusWarp>(actor) != nullptr &&
			(obj.behavior.function != nullptr || obj.behavior.object != nullptr)) {
			// Only BEHAVIOR::WARP warps, see RunGameBehavior()
			return true;
		}

		// What the object is to players, the game handles a pickup as one, anything else as special
		std::uint32_t playerHandling = (obj._playerHandlingSet ? ResolveSetPlayerHandling(obj._playerHandling)
			: (runtime_cast<Actors::Collectibles::CollectibleBase>(actor) != nullptr || GetDefaultPlayerHandling(obj.eventID) == hPICKUP ? hPICKUP : hSPECIAL));

		if (obj._playerHandlingSet && playerHandling == hPARTICLE) {
			// A particle collides with nothing, players and bullets go through it whatever its `bulletHandling` is, as in JJ2+ -
			// a moth flies off a player by its behavior there, here by the collision (a script can make them particles)
			return (player == nullptr || runtime_cast<Actors::Environment::Moth>(actor) == nullptr);
		}
		if (obj._playerHandlingSet && (playerHandling == hDYING || playerHandling == hSPECIALDONE)) {
			// A dying enemy and a special object that's done (an enemy a script let live) collide with nothing either
			return true;
		}

		if (player != nullptr && obj._playerHandlingSet && playerHandling == hHURT) {
			// Hurts a player who touches it, an attack doesn't hurt it
			if (!player->IsInvulnerable()) {
				player->TakeDamage(1, 4.0f * (player->GetPos().X > actor->GetPos().X ? 1.0f : -1.0f));
			}
			return true;
		}

		if (player != nullptr && obj._playerHandlingSet && playerHandling != hPICKUP && !obj._scriptedCollisions &&
			runtime_cast<Actors::Collectibles::CollectibleBase>(actor) != nullptr) {
			// A pickup of the game a script made something else isn't collected (food that bumps or walks) - an
			// enemy is hurt by an attack and hurts otherwise, as one of the game, anything else is the behavior's
			if (playerHandling == 0) {
				if (player->GetSpecialMove() != Actors::Player::SpecialMoveType::None || player->HasSugarRush()) {
					actor->DecreaseHealth(4, player);
				} else {
					player->TakeDamage(1, 4.0f * (player->GetPos().X > actor->GetPos().X ? 1.0f : -1.0f));
				}
			}
			return true;
		}

		if (player != nullptr) {
			if (playerHandling == hPICKUP && obj.curFrame != 0) {
				// See TouchPlayersAsPickup()
				return true;
			}
			if (!obj._scriptedCollisions || (playerHandling != hPICKUP && playerHandling != hSPECIAL)) {
				return false;
			}

			jjPLAYER* p = _levelScripts->GetPlayerBackingStore(player);
			if (playerHandling == hPICKUP) {
				// Whatever the script does, the game doesn't collect it
				CallObjectHit(_levelScripts, obj, nullptr, p, 0);
				return true;
			}
			if (TouchesPlayersByBox()) {
				// See TouchPlayersByBox()
				return true;
			}
			// A special object is told of every touch by its force, as measured in JJ2+, and the game never collects it (bombs or
			// breath made of food) - once in a tick, the game collides in every frame
			std::int32_t currentTick = _levelScripts->GetGameTick();
			if (_playerHitTick != currentTick) {
				_playerHitTick = currentTick;
				CallObjectHit(_levelScripts, obj, nullptr, p, GetTouchForce(_levelScripts, obj, *player));
			}
			return true;
		}

		if (obj._ricochetProp) {
			ApplyCausesRicochet(_levelScripts, actor, shot);
		}
		if (obj._bulletHandlingSet) {
			if (obj._bulletHandling == hIGNOREBULLET) {
				return true;
			}
			if (obj._bulletHandling == hDESTROYBULLET) {
				// The bullet stops without harm
				shot->DecreaseHealth(INT32_MAX);
				return true;
			}
			if (obj._bulletHandling == hDETECTBULLET) {
				// The behavior is told of the bullet in every tick they touch, which doesn't harm the object - the bullet isn't
				// destroyed, the behavior stops it or lets it fly on (a ricochet, a fireball going through)
				std::int32_t currentTick = _levelScripts->GetGameTick();
				if (obj._scriptedCollisions && (_bulletHitShot != shot || _bulletHitTick != currentTick)) {
					_bulletHitShot = shot;
					_bulletHitTick = currentTick;
					Actors::Player* shooter = shot->GetOwner();
					jjOBJ* bullet = _levelScripts->GetObjectView(shot);
					std::uint32_t bulletState = (bullet != nullptr ? bullet->state : 0);
					CallObjectHit(_levelScripts, obj, bullet, shooter != nullptr ? _levelScripts->GetPlayerBackingStore(shooter) : nullptr, shot->GetStrength());
					if (bullet != nullptr && bullet->state == sEXPLODE && bulletState != sEXPLODE) {
						StopBullet(bullet, shot);
					}
				}
				return true;
			}
		}

		jjOBJ* bullet = _levelScripts->GetObjectView(shot);
		if (obj._playerHandlingSet && playerHandling == 0 && !obj._scriptedCollisions &&
			runtime_cast<Actors::Collectibles::CollectibleBase>(actor) != nullptr) {
			// A pickup of the game a script made an enemy is hurt by bullets as one of the game, a bullet with `var[6] & 16` goes
			// through it (a sword) and hurts it again only once it stopped flashing
			bool goesThrough = (bullet != nullptr && (bullet->get_var(6) & 16) != 0);
			if (shot->GetFrozenDuration() > 0.0f && obj._freezable && obj.state != sKILL) {
				// A freezing bullet freezes it instead, as JJ2+ does (its behavior thaws it), see PushToActor()
				if (obj.state != sFREEZE) {
					obj.oldState = obj.state;
					obj.state = sFREEZE;
				}
				obj.freeze = std::uint8_t(std::clamp<std::int32_t>(std::int32_t(std::lround(shot->GetFrozenDuration() * 70.0f / 60.0f)), 1, UINT8_MAX));
				shot->DecreaseHealth(INT32_MAX);
				return true;
			}
			if (!goesThrough || obj.justHit == 0) {
				actor->DecreaseHealth(shot->GetStrength(), shot);
				obj.justHit = 5;
			}
			if (!goesThrough) {
				shot->DecreaseHealth(INT32_MAX);
			}
			return true;
		}
		if (!obj._scriptedCollisions || playerHandling != hSPECIAL) {
			if (!obj._freezable && shot->GetFrozenDuration() > 0.0f && runtime_cast<Actors::Enemies::EnemyBase>(actor) != nullptr) {
				// An enemy a script made unfreezable isn't frozen by the game, the bullet ends on it
				if (shot->GetStrength() > 0) {
					actor->DecreaseHealth(shot->GetStrength(), shot);
				}
				shot->DecreaseHealth(INT32_MAX);
				return true;
			}
			return false;
		}

		// The force of a bullet is its damage, as the `animSpeed` of a bullet in JJ2+
		Actors::Player* owner = shot->GetOwner();
		jjPLAYER* p = (owner != nullptr ? _levelScripts->GetPlayerBackingStore(owner) : nullptr);
		std::uint32_t bulletState = (bullet != nullptr ? bullet->state : 0);
		bool handled = CallObjectHit(_levelScripts, obj, bullet, p, shot->GetStrength());
		if (bullet != nullptr && bullet->state == sEXPLODE && bulletState != sEXPLODE) {
			// The script stopped the bullet, which ends it as hitting anything does (snowmen, enemies of Jazz1)
			StopBullet(bullet, shot);
		}
		return handled;
	}

	ScriptSceneryObject::ScriptSceneryObject()
		: _phase(Phase::Whole)
	{
	}

	Task<bool> ScriptSceneryObject::OnActivatedAsync(const Actors::ActorActivationDetails& details)
	{
		SetState(Actors::ActorState::ForceDisableCollisions, true);
		SetState(Actors::ActorState::CanBeFrozen | Actors::ActorState::CollideWithTileset | Actors::ActorState::CollideWithOtherActors |
			Actors::ActorState::ApplyGravitation, false);
		UpdatePhase(true);
		async_return true;
	}

	void ScriptSceneryObject::OnUpdate(float timeMult)
	{
		// The tile breaks by itself, this is all the behavior of the game does here
		UpdatePhase(false);
	}

	bool ScriptSceneryObject::OnDraw(RenderQueue& renderQueue)
	{
		// The tile is the scenery
		return true;
	}

	bool ScriptSceneryObject::OnPerish(Actors::ActorBase* collider)
	{
		// A script kills scenery to break it, as JJ2+ does (a wall opens when a boss is beaten)
		auto* tileMap = _levelHandler->TileMap();
		std::int32_t tx = std::int32_t(_pos.X) / Tiles::TileSet::DefaultTileSize;
		std::int32_t ty = std::int32_t(_pos.Y) / Tiles::TileSet::DefaultTileSize;
		if (tileMap != nullptr && tileMap->IsTileDestructible(tx, ty)) {
			tileMap->AdvanceDestructibleTileAnimation(tx, ty, INT16_MAX);
		}
		return ActorBase::OnPerish(collider);
	}

	void ScriptSceneryObject::UpdatePhase(bool activating)
	{
		auto* tileMap = _levelHandler->TileMap();
		bool destroyed = (tileMap != nullptr && tileMap->IsTileDestroyed(std::int32_t(_pos.X) / Tiles::TileSet::DefaultTileSize,
			std::int32_t(_pos.Y) / Tiles::TileSet::DefaultTileSize));
		if (!destroyed) {
			// Also a tile made whole again, by going back to a checkpoint
			_phase = Phase::Whole;
		} else if (_phase == Phase::Whole) {
			// Collapsing scenery collapses in this update, the next one finds it broken (a tile broken already isn't)
			_phase = (!activating && GetSpawnEventType() == EventType::SceneryCollapse ? Phase::Collapsing : Phase::Broken);
		} else {
			_phase = Phase::Broken;
		}
	}

	Task<bool> ScriptEventObject::OnActivatedAsync(const Actors::ActorActivationDetails& details)
	{
		SetState(Actors::ActorState::CanBeFrozen | Actors::ActorState::CollideWithTileset | Actors::ActorState::ApplyGravitation, false);
		async_return true;
	}

	bool ScriptEventObject::OnDraw(RenderQueue& renderQueue)
	{
		// Only the behavior of the script draws it
		return true;
	}

	void ScriptObjectHost::StopBullet(jjOBJ* bullet, Actors::ActorBase* shot)
	{
		if (bullet != nullptr && bullet->_host != nullptr && (bullet->behavior.function != nullptr || bullet->behavior.object != nullptr)) {
			bullet->_synced.State = sEXPLODE;
			shot->SetState(Actors::ActorState::CollideWithOtherActors, false);
			return;
		}
		shot->DecreaseHealth(INT32_MAX);
	}

	bool ScriptObjectHost::OnPerish(Actors::ActorBase* actor, Actors::ActorBase* collider)
	{
		if (_breaking) {
			if (runtime_cast<Actors::Solid::TriggerCrate>(actor) != nullptr) {
				// Hit again before its behavior broke it (a buttstomp hits in more than one frame) - it doesn't perish by itself,
				// which would switch the trigger and empty the event BEHAVIOR::CRATE and the script read the trigger from
				actor->_health = 1;
				return true;
			}
			return false;
		}
		if (auto* boss = runtime_cast<Actors::Bosses::BossBase>(actor); boss != nullptr && boss->CountsDownDeath()) {
			// It dies by itself, the behavior sees it in STATE::DONE as in JJ2+ (never KILL)
			return false;
		}
		bool hasBehavior = (_obj->behavior.function != nullptr || _obj->behavior.object != nullptr);
		if (runtime_cast<Actors::Solid::GenericContainer>(actor) != nullptr) {
			// As measured in JJ2+, a hit puts a crate in STATE::ACTION, and the behavior breaks it by BEHAVIOR::CRATE then
			if (hasBehavior) {
				_breaking = true;
				_drawn = false;
				_levelScripts->BreakObject(_obj->objectID);
			}
			return false;
		}
		if (hasBehavior && runtime_cast<Actors::Solid::TriggerCrate>(actor) != nullptr) {
			// So is a trigger crate, BEHAVIOR::CRATE switches the trigger then and only then it's killed - scripts save the
			// triggers when they see it killed, the trigger is in them (see ScriptLegacyObject::BreakCrate())
			if (!_breaking) {
				_breaking = true;
				_drawn = false;
				actor->PlaySfx("Break"_s);
				_levelScripts->BreakObject(_obj->objectID);
			}
			actor->_health = 1;
			return true;
		}

		// Killed by the game, the script killed it already otherwise and its behavior has seen it
		if (_obj->state == sKILL) {
			return false;
		}
		if (hasBehavior && _obj->state != sEXPLODE && runtime_cast<Actors::Weapons::ShotBase>(actor) != nullptr) {
			// A bullet that hit something or ran out explodes in JJ2, its behavior shows it then (the sparks of a firework, the
			// explosion of a rocket) and deletes it, it hits nothing more
			PullFromActor(_levelScripts, *_obj, *actor, false);
			_obj->state = sEXPLODE;
			_obj->_synced.State = sEXPLODE;
			actor->_health = 1;
			actor->SetState(Actors::ActorState::CollideWithOtherActors, false);
			return true;
		}

		LevelScriptLoader::EffectScope effectScope(_levelScripts, _obj);
		PullFromActor(_levelScripts, *_obj, *actor, false);
		_obj->state = sKILL;
		_obj->energy = 0;
		// A pickup that's collected only sparkles (the game shows it), as in the original it never bursts, also with a frame of a
		// script (food of other sprites)
		const bool isCollectible = (runtime_cast<Actors::Collectibles::CollectibleBase>(actor) != nullptr);
		if (hasBehavior) {
			// The behavior sees the object killed in a tick of its own, as in JJ2+, most make their particles then (the enemies
			// of Jazz1), the object of the game is gone after it - unless the behavior gives it energy and another state
			// again, JJ2 kills only what a behavior lets die (puppet hands go on to the next puppet)
			jjBEHAVIOR behavior = _obj->behavior;
			_ranOwnBehavior = false;
			CallScriptBehavior(_levelScripts, *_obj, behavior);
			if (_obj->state != sKILL && _obj->energy > 0) {
				actor->_health = _obj->energy;
				_obj->_synced.Energy = _obj->energy;
				_obj->_synced.State = _obj->state;
				return true;
			}
			jjOBJ* colliderView = (collider != nullptr ? _levelScripts->GetObjectView(collider) : nullptr);
			bool killedByShot = (runtime_cast<Actors::Weapons::ShotBase>(collider) != nullptr || (colliderView != nullptr && colliderView->IsBullet()));
			if ((_ranOwnBehavior || killedByShot) && !isCollectible && _obj->_skinAnim > 0 && _obj->curFrame != 0) {
				// A behavior of the game it ran bursts the frame the object shows (zombie dogs), and so does a bullet that
				// kills it whatever its behavior does then (smelly ghosts, measured in JJ2+) - the game makes it, so it dies
				// as the objects of the game do (burnt by fire...), see below
				CreateDeathEffect(actor, collider);
			}
		} else if (!isCollectible && _obj->_skinAnim > 0 && _obj->curFrame != 0) {
			// The behavior of the game bursts the frame the object shows, which is one of the script (penguins made of lizards),
			// the debris of the object of the game would be of the animation it doesn't show
			CreateDeathEffect(actor, collider);
		}
		return false;
	}

	void ScriptObjectHost::CreateDeathEffect(Actors::ActorBase* actor, Actors::ActorBase* collider)
	{
		Actors::ParticleDebrisEffect effect = (collider != nullptr ? collider->GetKillEffect() : Actors::ParticleDebrisEffect::Unknown);
		if (effect == Actors::ParticleDebrisEffect::Unknown) {
			// A frozen object shatters, as measured in JJ2+
			if (actor->IsFrozen() || _obj->freeze > 0) {
				effect = Actors::ParticleDebrisEffect::Frozen;
			} else if (_obj->yPos > _levelScripts->GetLevelHandler()->GetWaterLevel()) {
				effect = Actors::ParticleDebrisEffect::StandardInWater;
			} else {
				effect = Actors::ParticleDebrisEffect::Standard;
			}
		}
		Vector2f speed;
		if (effect == Actors::ParticleDebrisEffect::Frozen) {
			speed = actor->_speed;
		} else if (effect == Actors::ParticleDebrisEffect::Lightning && collider != nullptr) {
			speed = actor->_pos - collider->_pos;
		} else if (collider != nullptr) {
			speed = collider->_speed;
		}
		_levelScripts->CreateFrameDeathEffect(Vector2f(_obj->xPos, _obj->yPos), _obj->curFrame, _obj->direction, effect, speed, actor->_renderer.GetLayer());
	}

	bool ScriptObjectHost::OwnsDebris() const
	{
		// The debris of an object showing an animation of a script would be of the one it doesn't show (snowmen break
		// into their own pieces, the script makes them)
		return (_breaking || _obj->_skinAnim > 0);
	}

	Actors::ParticleDebrisEffect ScriptObjectHost::GetKillEffect() const
	{
		return _obj->GetBulletKillEffect();
	}

	bool ScriptObjectHost::OwnsLights() const
	{
		// A bullet of a weapon of a script is lit as the script says (see IsScriptedBullet())
		return (_ownsLights || IsScriptedBullet() || (_obj->_synced.LightType != 0 && _obj->HasScriptLight()));
	}

	bool ScriptObjectHost::IsIlluminated() const
	{
		return (_obj->lightType == lightLASER && (OwnsLights() || _obj->HasScriptLight()));
	}

	bool ScriptObjectHost::OnTileDeactivated(Actors::ActorBase* actor)
	{
		if (!_obj->_deactivates) {
			return false;
		}
		if (_nextTick < 0 || _breaking) {
			return true;
		}
		// Not a change by the script, see PushToActor()
		_obj->state = sDEACTIVATE;
		_obj->_synced.State = sDEACTIVATE;
		return false;
	}

	void ScriptObjectHost::OnEmitLights(Actors::ActorBase* actor, SmallVectorImpl<LightEmitter>& lights)
	{
		// The object of the game lights itself as it does in the game, unless it's illuminated or a bullet of a script
		if (OwnsLights() || _obj->HasScriptLight()) {
			EmitObjectLight(*_obj, actor->_pos, _levelScripts->GetGameTick(), lights);
		}
	}

	bool ScriptObjectHost::OnUpdateHitbox(Actors::ActorBase* actor)
	{
		AABBf hitbox;
		if (!GetPlatformBox(hitbox) && !GetFrameHitbox(*actor, hitbox)) {
			return false;
		}
		actor->AABBInner = hitbox;
		return true;
	}

	bool ScriptObjectHost::GetPlatformBox(AABBf& box)
	{
		// A platform only while the behavior makes it one, in every tick
		if (_platformTick == NoPlatform || !_levelScripts->IsRecentTick(_platformTick) || !UpdateFrameBounds()) {
			return false;
		}
		// As wide as its frame, the top where the feet of a player stand (see GetPlatformTop())
		float width = float(_platformWidth > 0 ? _platformWidth : _frameRect.W);
		float left = _obj->xPos + PositionOffset + (_platformWidth > 0 ? -width * 0.5f
			: (_obj->direction < 0 ? float(-_frameRect.X - _frameRect.W) : float(_frameRect.X)));
		float top = GetPlatformTop(*_obj, _platformHeight) + PositionOffset;
		box = AABBf(left, top, left + width, top + 8.0f);
		return true;
	}

	float ScriptObjectHost::GetPlatformTop(const jjOBJ& obj, std::int32_t height)
	{
		// 24 pixels above the object stands a player on a platform of the game (measured in JJ2+, whatever the frame is), the
		// top is half of a `height` above it then - so 8, which JJ2+ takes for no height, gives the same
		constexpr float StandingTop = 5.0f;
		return obj.yPos - (height > 0 ? float(height) * 0.5f + 1.0f : StandingTop);
	}

	void ScriptObjectHost::BePlatform(float xOld, float yOld, std::int32_t width, std::int32_t height)
	{
		if (_platformTick == NoPlatform) {
			_solidBeforePlatform = _actor->GetState(Actors::ActorState::IsSolidObject);
		}
		_platformTick = _levelScripts->GetRunningTick();
		_platformWidth = std::int16_t(std::clamp<std::int32_t>(width, 0, INT16_MAX));
		_platformHeight = std::int16_t(std::clamp<std::int32_t>(height, 0, INT16_MAX));
		AABBf box;
		if (!GetPlatformBox(box)) {
			return;
		}

		// It's solid while it carries someone, or its own frame would be under the player
		bool carrying = CarryPlayers(_levelScripts, _actor, *_obj, box, Vector2f(_obj->xPos - xOld, _obj->yPos - yOld));
		_actor->SetState(Actors::ActorState::IsSolidObject, carrying || _solidTick != INT32_MIN);
		_actor->AABBInner = box;
	}

	bool ScriptObjectHost::CarryPlayers(LevelScriptLoader* levelScripts, Actors::ActorBase* platform, const jjOBJ& obj, const AABBf& box, Vector2f delta)
	{
		if (levelScripts->IsRecordingObjectDraws()) {
			// A client carries its player itself, by the box
			ObjectDraw recorded = ObjectDraw::Make(ObjectDraw::KindType::Platform, box.L, box.T, 0, 0, 0, 0);
			recorded.ScaleX = box.R - box.L;
			recorded.ScaleY = box.B - box.T;
			levelScripts->RecordObjectDraw(Death::move(recorded));
		}
		return CarryPlayers(levelScripts, platform, obj.xPos, box, delta);
	}

	bool ScriptObjectHost::CarryPlayers(LevelScriptLoader* levelScripts, Actors::ActorBase* platform, float objX, const AABBf& box, Vector2f delta)
	{
		// A player standing on it goes along with it, one falling onto it from above stands on it then
		bool carrying = false;
		auto* levelHandler = levelScripts->GetLevelHandler();
		for (Actors::Player* player : levelScripts->GetPlayers()) {
			Vector2f pos = player->GetPos();
			float feet = player->AABBInner.B;
			bool over = (pos.X + delta.X >= box.L && pos.X + delta.X <= box.R);
			bool standing = (player->GetCarryingObject() == platform);
			if (!standing) {
				if (player->GetCarryingObject() != nullptr || player->GetSpeed().Y < 0.0f || !over ||
					feet < box.T - 3.0f || feet > box.T + std::max(player->GetSpeed().Y * 2.0f, 6.0f)) {
					continue;
				}
			} else if (!over || player->GetSpeed().Y < 0.0f) {
				player->CancelCarryingObject();
				continue;
			}

			Vector2f target(pos.X + (standing ? delta.X : 0.0f), box.T - (feet - pos.Y));
			if (standing && player->GetSpeed().X == 0.0f) {
				// Whole pixels off the object while standing still, as on a platform of the game (see MovingPlatform::OnUpdate())
				target.X = objX + std::round(target.X - objX);
			}
			if (auto* tiles = levelHandler->TileMap()) {
				Tiles::TileCollisionParams params = { Tiles::TileDestructType::None, false };
				if (!tiles->IsTileEmpty(player->AABBInner + (target - pos), params)) {
					target.X = pos.X;
					if (!tiles->IsTileEmpty(player->AABBInner + (target - pos), params)) {
						player->CancelCarryingObject();
						continue;
					}
				}
			}
			player->MoveInstantly(target, Actors::MoveType::Absolute | Actors::MoveType::Force);
			player->UpdateCarryingObject(platform);
			carrying = true;
		}
		return carrying;
	}

	void ScriptObjectHost::ClearPlatform()
	{
		// A platform is as solid as before BePlatform() again, an object solid by itself stays (pushable boxes)
		bool wasPlatform = (_platformTick != NoPlatform);
		_platformTick = NoPlatform;
		for (Actors::Player* player : _actor->_levelHandler->GetPlayers()) {
			player->CancelCarryingObject(_actor);
		}
		if (wasPlatform && !_actor->GetState(Actors::ActorState::IsDestroyed)) {
			_actor->SetState(Actors::ActorState::IsSolidObject, _solidBeforePlatform || _solidTick != INT32_MIN);
		}
	}

	void ScriptObjectHost::BeSolid()
	{
		_solidTick = std::max<std::int32_t>(_nextTick - 1, 0);
		if (!_actor->GetState(Actors::ActorState::IsSolidObject) && !_actor->GetState(Actors::ActorState::IsDestroyed)) {
			_actor->SetState(Actors::ActorState::IsSolidObject, true);
			if (!_actor->GetState(Actors::ActorState::ForceDisableCollisions)) {
				_actor->SetState(Actors::ActorState::IsDirty, true);
			}
		}
	}

	void ScriptObjectHost::LiftStandingPlayers(LevelScriptLoader* levelScripts, const AABBf& oldBox, float deltaY)
	{
		constexpr float Reach = 2.0f;
		for (Actors::Player* player : levelScripts->GetPlayers()) {
			const AABBf& p = player->AABBInner;
			if (player->GetHealth() <= 0 || p.R <= oldBox.L || p.L >= oldBox.R || p.B < oldBox.T - Reach || p.B > oldBox.T + Reach ||
				player->GetSpeed().Y < 0.0f) {
				continue;
			}
			auto* tiles = levelScripts->GetLevelHandler()->TileMap();
			Tiles::TileCollisionParams params = { Tiles::TileDestructType::None, false };
			if (tiles == nullptr || tiles->IsTileEmpty(p + Vector2f(0.0f, deltaY), params)) {
				player->MoveInstantly(Vector2f(0.0f, deltaY), Actors::MoveType::Relative | Actors::MoveType::Force);
			}
		}
	}

	bool ScriptObjectHost::GetFrameHitbox(const Actors::ActorBase& actor, AABBf& hitbox)
	{
		// Enemies are hit by their frames in JJ2 too (pickups a script made enemies), a pickup of the game is a few pixels
		// big - bullets of scripts collide by their frames (see CollideByFrame())
		bool isSolid = actor.GetState(Actors::ActorState::IsSolidObject);
		if (isSolid && _solidTick != INT32_MIN && GetSolidObjectBox(_levelScripts, *_obj, hitbox)) {
			// Solid by its behavior (see BeSolid())
			return true;
		}
		// A special object the script collides itself is touched by its frame too (poles of a single column of pixels)
		bool hitsByFrame = (isSolid || (_obj->_playerHandlingSet && (_obj->get_playerHandling() == 0 ||
			(_obj->get_playerHandling() == hSPECIAL && _obj->_scriptedCollisions))));
		if (_obj->_skinAnim <= 0 || _obj->curFrame == 0 || !hitsByFrame) {
			return false;
		}
		if (!UpdateFrameBounds()) {
			return false;
		}

		// Flipped as the frame is drawn (see DrawFrame())
		const Recti& bounds = _pixelBounds;
		float left = (actor.IsFacingLeft() ? float(-bounds.X - bounds.W) : float(bounds.X));
		float x = actor._pos.X - PositionOffset;
		float y = actor._pos.Y - PositionOffset;
		hitbox = AABBf(x + left, y + float(bounds.Y), x + left + float(bounds.W), y + float(bounds.Y + bounds.H));

		// The frame reaches up to 3 pixels into the ground it's put on (see FindFrameGround()), the hitbox ends above it, or
		// the object couldn't be pushed along the ground
		auto* tileMap = actor._levelHandler->TileMap();
		if (isSolid && tileMap != nullptr) {
			Tiles::TileCollisionParams params = { Tiles::TileDestructType::None, true };
			float column = std::floor(x);
			for (std::int32_t i = 0; i < 4 && hitbox.B - hitbox.T > 1.0f; i++) {
				float row = std::floor(hitbox.B);
				if (tileMap->IsTileEmpty(AABBf(column, row, column, row), params)) {
					break;
				}
				hitbox.B -= 1.0f;
			}
		}
		return true;
	}

	bool ScriptObjectHost::IsFrameOnGround(const Actors::ActorBase& actor)
	{
		auto* tileMap = actor._levelHandler->TileMap();
		if (tileMap == nullptr || !UpdateFrameBounds()) {
			return false;
		}
		Tiles::TileCollisionParams params = { Tiles::TileDestructType::None, true };
		float x = std::floor(actor._pos.X - PositionOffset);
		float y = std::floor(actor._pos.Y - PositionOffset) + float(_frameRect.Y + _frameRect.H);
		float boxTop;
		return (!tileMap->IsTileEmpty(AABBf(x, y, x, y), params) || FindBoxBelow(actor, x, y, boxTop));
	}

	bool ScriptObjectHost::IsSolidForBoxes()
	{
		// A class of a behavior tells it by `onIsSolid()`, one without it isn't, any other box is
		if (!_isBox || _actor->GetState(Actors::ActorState::IsDestroyed)) {
			return false;
		}
		if (_obj->behavior.object != nullptr) {
			return CallIsSolid(_levelScripts, *_obj);
		}
		return true;
	}

	bool ScriptObjectHost::FindBoxBelow(const Actors::ActorBase& actor, float x, float y, float& top)
	{
		// Another box with the pixel in its frame, the box rests on its top then (gifts stacked on each other)
		bool found = false;
		AABBf probe(x - 1.0f, y - 1.0f, x + 1.0f, y + 1.0f);
		actor._levelHandler->FindCollisionActorsByAABB(const_cast<Actors::ActorBase*>(&actor), probe, [&](Actors::ActorBase* other) {
			if (other == &actor) {
				return true;
			}
			jjOBJ* view = _levelScripts->GetObjectView(other);
			ScriptObjectHost* host = (view != nullptr ? view->_host : nullptr);
			if (host == nullptr || host == this || !host->UpdateFrameBounds()) {
				return true;
			}
			const Recti& rect = host->_frameRect;
			float left = view->xPos + (view->direction < 0 ? float(-rect.X - rect.W) : float(rect.X));
			float otherTop = view->yPos + float(rect.Y);
			if (x >= left && x < left + float(rect.W) && y >= otherTop && y < otherTop + float(rect.H) && host->IsSolidForBoxes()) {
				top = otherTop;
				found = true;
				return false;
			}
			return true;
		});
		return found;
	}

	bool ScriptObjectHost::UpdateFrameBounds()
	{
		if (_boundsFrame != _obj->curFrame) {
			_boundsFrame = _obj->curFrame;
			if (!_levelScripts->GetAnimationTables().GetFrameBounds(_boundsFrame, _frameRect, _pixelBounds)) {
				_frameRect = {};
				_pixelBounds = {};
			}
		}
		return (_pixelBounds.W > 0);
	}

	bool ScriptObjectHost::FindFrameGround(const Actors::ActorBase& actor, float& offset)
	{
		auto* tileMap = actor._levelHandler->TileMap();
		if (tileMap == nullptr || !UpdateFrameBounds()) {
			return false;
		}

		// As measured in JJ2+, the object goes down by 4 pixels at a time until the pixel right below the bottom of its
		// frame where it is (not the pixels of the frame) is in the ground, so the frame can reach up to 3 pixels into it
		// - or up out of the ground the same way
		constexpr std::int32_t Step = 4;
		constexpr std::int32_t MaxSteps = 32;
		Tiles::TileCollisionParams params = { Tiles::TileDestructType::None, true };
		float x = std::floor(actor._pos.X - PositionOffset);
		float bottom = std::floor(actor._pos.Y - PositionOffset) + float(_frameRect.Y + _frameRect.H);
		auto isMasked = [&](std::int32_t steps) {
			float y = bottom + float(steps * Step);
			// The edges of the rectangle are pixels of it, so it's a single pixel
			return !tileMap->IsTileEmpty(AABBf(x, y, x, y), params);
		};

		float boxTop;
		if (FindBoxBelow(actor, x, bottom, boxTop)) {
			// On another box it rests right on its top
			offset = (boxTop - 1.0f) - bottom;
			return true;
		}

		std::int32_t steps = 0;
		if (isMasked(0)) {
			while (steps > -MaxSteps && isMasked(steps - 1)) {
				steps--;
			}
		} else {
			while (steps < MaxSteps && !isMasked(steps)) {
				steps++;
			}
		}
		if (steps <= -MaxSteps || steps >= MaxSteps) {
			return false;
		}
		offset = float(steps * Step);
		return true;
	}

	void ScriptObjectHost::UpdateFrameHitbox(Actors::ActorBase& actor)
	{
		AABBf hitbox;
		if (GetPlatformBox(hitbox)) {
			// Neither put on the ground nor as big as its frame (see BePlatform())
			actor.AABBInner = hitbox;
			return;
		}
		if (_platformTick != NoPlatform) {
			// The behavior made it a platform no more
			ClearPlatform();
		}
		bool hasFrameHitbox = GetFrameHitbox(actor, hitbox);
		if (hasFrameHitbox && !_hasFrameHitbox && actor.GetState(Actors::ActorState::IsSolidObject) && _solidTick == INT32_MIN) {
			// The object of the game stood on the ground by a hitbox of its own, it's put on the ground by its frame as JJ2+
			// puts its crates on the ground when they start (see FindFrameGround()) - and it stays there, a frame that reaches
			// into a slope by a corner would slide down it. Only a crate, the others are put on the ground by their scripts
			// (snowmen, which a frame reaching down a slope would sink into the ground)
			float offset;
			bool onGround = FindFrameGround(actor, offset);
			if (onGround) {
				actor.MoveInstantly(Vector2f(0.0f, offset), Actors::MoveType::Relative | Actors::MoveType::Force);
				actor._speed = Vector2f::Zero;
				hitbox.T += offset;
				hitbox.B += offset;
				_obj->yPos = actor._pos.Y - PositionOffset;
				_obj->ySpeed = 0.0f;
				_obj->_synced.YPos = _obj->yPos;
				_obj->_synced.YSpeed = 0.0f;
				if (actor.GetState(Actors::ActorState::ApplyGravitation)) {
					actor.SetState(Actors::ActorState::ApplyGravitation, false);
					_heldInPlace = true;
				}
			}
		} else if (!hasFrameHitbox && _heldInPlace) {
			// The object of the game stands on the ground by its own hitbox again, unless it's gone already
			if (actor._health > 0 && !actor.GetState(Actors::ActorState::IsDestroyed)) {
				actor.SetState(Actors::ActorState::ApplyGravitation, true);
			}
			_heldInPlace = false;
		}
		_hasFrameHitbox = hasFrameHitbox;
		if (hasFrameHitbox) {
			// An object standing still is otherwise never found by its new frame (a pole growing to its length)
			bool changed = (actor.AABBInner.L != hitbox.L || actor.AABBInner.T != hitbox.T || actor.AABBInner.R != hitbox.R || actor.AABBInner.B != hitbox.B);
			actor.AABBInner = hitbox;
			if (changed && !actor.GetState(Actors::ActorState::ForceDisableCollisions)) {
				actor.SetState(Actors::ActorState::IsDirty, true);
			}
		}
	}

	void ScriptObjectHost::RunOwnBehavior(bool draw)
	{
		if (_isRunningOwnBehavior) {
			return;
		}
		if (_obj->state == sDEACTIVATE) {
			// The behaviors of the game deactivate an object told to
			Deactivate();
			return;
		}

		bool ownState = (runtime_cast<Actors::Enemies::Dragonfly>(_actor) != nullptr ? IsDragonflyState(_obj->state) :
			(runtime_cast<Actors::Bosses::Bubba>(_actor) != nullptr ? IsBubbaState(_obj->state) : true));
		if (!ownState && _obj->state != sFREEZE && _obj->state != sKILL) {
			// BEHAVIOR::DRAGONFLY and BUBBA only draw it in a state they don't know, the script moves it then
			if (draw) {
				_drawn = true;
			}
			_ranOwnBehavior = true;
			return;
		}

		_isRunningOwnBehavior = true;
		if (_obj->_movedByBehavior && runtime_cast<Actors::Enemies::Doggy>(_actor) != nullptr) {
			// A walker the script moved itself (BEHAVIOR::WALKINGENEMY) runs on its own again, on the ground (a zombie dog's dash)
			_actor->SetState(Actors::ActorState::ApplyGravitation | Actors::ActorState::CollideWithTileset, true);
			_obj->_movedByBehavior = false;
		}
		if (_obj->state == sSTART && runtime_cast<Actors::Solid::MovingPlatform>(_actor) != nullptr) {
			// JJ2 reads the speed of a platform of the tile at its origin on its first update, a script may change it after the
			// platform was made (by the difficulty, say) - the second parameter, 6 bits with a sign
			std::uint32_t word = _levelScripts->GetOriginalEvent(std::int32_t(_obj->xOrg) >> 5, std::int32_t(_obj->yOrg) >> 5);
			if ((word & 0xFF) == _obj->eventID) {
				std::int32_t speed = std::int32_t((word >> (EventTranslator::ParamsShift + 2)) & 0x3F);
				_obj->set_var(1, speed >= 32 ? speed - 64 : speed);
			}
		}
		// What the behavior changed so far goes to the object first, what the object did comes back
		auto stateBefore = _obj->state;
		UpdateSkin(*_obj);
		PushToActor(*_obj, *_actor);
		UpdateFrameHitbox(*_actor);
		if (runtime_cast<Actors::Solid::MovingPlatform>(_actor) == nullptr) {
			_actor->OnUpdate(_timeMult);
		}
		PullFromActor(_levelScripts, *_obj, *_actor);
		// The behaviors of the game leave the start state on their first update, scenery sleeps until it breaks and a bumper
		// until it's hit
		bool isVine = (runtime_cast<Actors::Environment::SwingingVine>(_actor) != nullptr);
		// A uterus and a rapier have their states and counters of their own already (see PullFromActor())
		bool ownStates = (runtime_cast<Actors::Bosses::Uterus>(_actor) != nullptr || runtime_cast<Actors::Enemies::Rapier>(_actor) != nullptr);
		if (!ownStates && _obj->state == sSTART) {
			bool sleeps = (runtime_cast<ScriptSceneryObject>(_actor) != nullptr || runtime_cast<Actors::Solid::PinballBumper>(_actor) != nullptr ||
				runtime_cast<Actors::Environment::Spring>(_actor) != nullptr);
			_obj->state = (isVine ? sACTION : (sleeps ? sSLEEP : sSTILL));
			_obj->_synced.State = _obj->state;
		} else if (!ownStates && (_obj->state == sSTILL || _obj->state == sWALK) && runtime_cast<Actors::Enemies::EnemyBase>(_actor) != nullptr) {
			// An enemy of the game walks in STATE::WALK there while it moves, scripts fire from it (ice demons)
			_obj->state = (std::abs(_obj->xSpeed) > 0.0f ? sWALK : sSTILL);
			_obj->_synced.State = _obj->state;
		}
		if (!ownStates && runtime_cast<Actors::Enemies::EnemyBase>(_actor) != nullptr && runtime_cast<Actors::Enemies::Bee>(_actor) == nullptr) {
			// Ticks in the current state, as JJ2+ counts them for walkers (scripts animate tuff demons by it) - a bee counts its own
			_obj->counter = (_obj->state == stateBefore ? _obj->counter + 1 : 0);
		}
		_isRunningOwnBehavior = false;

		_ranOwnBehavior = true;
		if (isVine) {
			DrawVine(draw);
		} else if (draw) {
			_drawn = true;
		}
	}

	void ScriptObjectHost::RunGameBehavior(std::uint32_t behavior, bool draw)
	{
		// BEHAVIOR::BUMP of JJ2+ is what the bumpers of pinball do (ghost bumpers made of food)
		constexpr std::uint32_t BehaviorBump = aCOUNT + 28;
		if (behavior == BehaviorBump) {
			behavior = (_obj->eventID == aPINCARROTBUMP ? aPINCARROTBUMP : aPIN500BUMP);
		}
		// The same for BEHAVIOR::PADDLE
		constexpr std::uint32_t BehaviorPaddle = aCOUNT + 31;
		if (behavior == BehaviorPaddle) {
			behavior = (_obj->eventID == aPINRIGHTPADDLE ? aPINRIGHTPADDLE : aPINLEFTPADDLE);
		}
		// A crate a script put in STATE::ACTION breaks as one that was hit (measured in JJ2+, garbage cans of food enemies), a
		// trigger crate switches its trigger as it breaks then (see ScriptLegacyObject::BreakCrate())
		constexpr std::uint32_t BehaviorCrate = aCOUNT + 9;
		if (behavior == BehaviorCrate && _obj->state == sACTION &&
			(runtime_cast<Actors::Solid::TriggerCrate>(_actor) != nullptr || runtime_cast<Actors::Solid::GenericContainer>(_actor) != nullptr)) {
			if (!_breaking) {
				_breaking = true;
				_drawn = false;
				_levelScripts->BreakObject(_obj->objectID);
			}
			return;
		}
		if (behavior == aSWINGVINE && runtime_cast<Actors::Environment::SwingingVine>(_actor) != nullptr) {
			RunSwingingVine(draw);
			return;
		}
		if (behavior == aPLAYERBULLET9 && runtime_cast<Actors::Weapons::ShotBase>(_actor) == nullptr) {
			RunElectroBullet(draw);
			return;
		}
		if (behavior == aUTERUSEL && Actors::Bosses::Uterus::GetShieldPartOwner(_actor) == nullptr) {
			RunSpikeBall(draw);
			return;
		}
		if (behavior == aTRIGGERSCENERY && _actor->GetSpawnEventType() == EventType::TriggerArea) {
			// The tile isn't switched by the trigger by itself where a behavior drives it (see SpawnSceneryObject()), the
			// behavior of the game switches it here: none (the second frame of an animated one) while the trigger is on, the
			// one it had otherwise
			if (_obj->state == sDEACTIVATE) {
				Deactivate();
				return;
			}
			if (auto* tileMap = _actor->_levelHandler->TileMap()) {
				Vector2i originTile = GetOriginTile(*_actor);
				std::uint8_t triggerId = std::uint8_t(_obj->get_var(3));
				std::uint16_t wanted = tileMap->GetTriggeredTile(std::uint16_t(_obj->get_var(0)), tileMap->GetTrigger(triggerId));
				std::int32_t layer = _levelScripts->GetLayerIndex(4);
				if (tileMap->GetTile(layer, originTile.X, originTile.Y) != wanted) {
					tileMap->SetTile(layer, originTile.X, originTile.Y, wanted);
				}
			}
			if (_obj->state == sSTART) {
				_obj->state = sSLEEP;
				_obj->_synced.State = _obj->state;
			}
			return;
		}
		// The behavior of another object of an event (food that behaves as BEHAVIOR::DOGGYDOGG) makes the object of
		// the game that object - JJ2+ runs it on whatever object, the game has it only in the object of its own
		if (behavior >= aGUN3AMMO3 && behavior < aCOUNT && !_swapRequested) {
			EventType type = _levelScripts->GetEventTranslator().FromOriginal(std::uint8_t(behavior), 0).Type;
			if (type != EventType::Empty && type != EventType::PassthroughEvent && type != _actor->GetSpawnEventType() &&
				_actor->GetSpawnEventType() != EventType::Empty && _actor->_levelHandler->EventSpawner()->CanSpawn(type)) {
				_swapRequested = true;
				_levelScripts->SwapActor(_obj->objectID, std::uint8_t(behavior));
			}
		}
		RunOwnBehavior(draw);

		if (runtime_cast<Actors::Environment::BonusWarp>(_actor) != nullptr) {
			// BEHAVIOR::WARP of JJ2+ warps the players it touches when it runs, not when the game collides them (a burger
			// booth moves the players away for it, buying burgers there isn't a warp)
			const AABBf& box = _actor->AABBInner;
			for (Actors::Player* player : _actor->_levelHandler->GetPlayers()) {
				Vector2f pos = player->GetPos();
				if (pos.X + 10.0f > box.L && pos.X - 10.0f < box.R && pos.Y + 20.0f > box.T && pos.Y - 8.0f < box.B) {
					static_cast<Actors::ActorBase*>(player)->OnHandleCollision(_actor);
				}
			}
		}
	}

	Actors::ActorBase* ScriptObjectHost::GetCreatorPlatform() const
	{
		constexpr std::uint32_t CreatorObject = 0;
		if (runtime_cast<Actors::Solid::MovingPlatform>(_actor) == nullptr || _obj->get_creatorType() != CreatorObject || _obj->get_creatorID() == 0) {
			return nullptr;
		}
		Actors::ActorBase* creator = _levelScripts->GetScriptObject(_obj->get_creatorID());
		return (creator != nullptr && creator != _actor && runtime_cast<Actors::Solid::MovingPlatform>(creator) != nullptr ? creator : nullptr);
	}

	void ScriptObjectHost::RunSwingingVine(bool draw)
	{
		// BEHAVIOR::SWINGINGVINE as measured in JJ2+, on the object - the vine of the game takes the swing over (trapezes hang a
		// bar from two of them, a script may swing them as it likes)
		jjOBJ& obj = *_obj;
		if (obj.state == sSTART) {
			obj.set_var(1, Actors::Environment::SwingingVine::DefaultLength);
			obj.set_var(2, Actors::Environment::SwingingVine::DefaultLength * 256);
			obj.set_var(3, 0);
			obj.state = sACTION;
		}
		std::int32_t position = obj.get_var(2);
		std::int32_t speed = obj.get_var(3);
		Actors::Environment::SwingingVine::AdvanceSwing(position, speed);
		obj.set_var(2, position);
		obj.set_var(3, speed);
		SetVineEnd(obj);

		auto* vine = static_cast<Actors::Environment::SwingingVine*>(_actor);
		Vector2f origin(obj.xOrg + PositionOffset, obj.yOrg + PositionOffset);
		if (_actor->_pos != origin) {
			_actor->MoveInstantly(origin, Actors::MoveType::Absolute | Actors::MoveType::Force);
		}
		vine->SetSwing(obj.get_var(1), position, speed);
		DrawVine(draw);
	}

	void ScriptObjectHost::SetVineEnd(jjOBJ& obj)
	{
		std::int32_t length = obj.get_var(1);
		std::int32_t position = obj.get_var(2);
		Vector2f tip = Actors::Environment::SwingingVine::GetLegacyTipOffset(length, position);
		obj.xPos = obj.xOrg + tip.X;
		obj.yPos = obj.yOrg + tip.Y;
		// From 0 on the left to 256 on the right, as measured
		std::int32_t halfLength = std::max<std::int32_t>(length, 1) * 2;
		std::int32_t side = (position >= 0 ? position / halfLength : -((-position + halfLength - 1) / halfLength));
		obj.set_var(0, side + 128);
	}

	void ScriptObjectHost::DrawVine(bool draw)
	{
		// The vine is drawn from the frame after `curFrame` in JJ2, the vine of the game draws itself if that's its own
		if (!draw || ContentResolver::Get().IsHeadless()) {
			return;
		}
		jjOBJ& obj = *_obj;
		std::int32_t cell = 0;
		bool translucent = false;
		auto* graphics = (obj.curFrame != 0 ? _levelScripts->GetAnimationTables().ResolveFrame(obj.curFrame + 1, cell, &translucent) : nullptr);
		if (graphics == nullptr || (_actor->_currentAnimation != nullptr && graphics == _actor->_currentAnimation->Base)) {
			_drawn = true;
			return;
		}
		ScriptWorldCanvas::SpriteDraw vineDraw = { graphics, cell, obj.xOrg, obj.yOrg, 0, 1.0f, 1.0f, 0, spriteType_NORMAL, 0,
			_levelScripts->GetLayerDrawZ(4), _levelScripts->GetVinePaletteOffset(spriteType_NORMAL, 0) };
		vineDraw.TranslucentFrame = translucent;
		vineDraw.VineLength = obj.get_var(1);
		vineDraw.VineCurvature = obj.get_var(2);
		_levelScripts->GetWorldCanvas().AddSprite(vineDraw);
	}

	std::shared_ptr<Actors::ActorBase> ScriptObjectHost::SpawnInPlace(LevelScriptLoader* levelScripts, Actors::ActorBase& actor, std::uint8_t eventId)
	{
		// With the parameters of the event it was made of, JJ2 reads them by the tile
		auto& translator = levelScripts->GetEventTranslator();
		std::uint32_t original = translator.ToOriginal(actor.GetSpawnEventType(), actor.GetSpawnEventParams());
		Compatibility::ConversionResult converted = translator.FromOriginal(eventId, original >> 12);
		if (converted.Type == EventType::Empty || converted.Type == EventType::PassthroughEvent) {
			return nullptr;
		}
		// The masks of vines are solid to the objects of JJ2+ (zombie dogs made of food walk on vines)
		Actors::ActorState flags = (actor.GetState() & (Actors::ActorState::IsCreatedFromEventMap | Actors::ActorState::IsFromGenerator)) |
			Actors::ActorState::CollideWithSuspendTiles;
		std::shared_ptr<Actors::ActorBase> spawned = actor._levelHandler->EventSpawner()->SpawnEvent(converted.Type, converted.Params,
			flags, Vector3i(std::int32_t(actor._pos.X), std::int32_t(actor._pos.Y), ILevelHandler::MainPlaneZ));
		if (spawned != nullptr) {
			spawned->_originTile = actor._originTile;
			spawned->SetFacingLeft(actor.IsFacingLeft());
			if (actor.GetState(Actors::ActorState::IsFromGenerator)) {
				// The generator waits for the new object to be gone, the old one would stay alive and drawn (ghost
				// bumpers showed the pretzels they're made of)
				if (auto* events = actor._levelHandler->EventMap()) {
					events->AttachGeneratorActor(actor._originTile.X, actor._originTile.Y, spawned);
				}
			}
		}
		return spawned;
	}

	void ScriptObjectHost::RunMonitor(bool draw)
	{
		_isBox = true;
		RunOwnBehavior(draw);
		if (_obj->state == sKILL || _obj->state == sFREEZE) {
			return;
		}

		bool falling;
		if (!_hasFrameHitbox) {
			// The object of the game stands on the ground by its own hitbox
			falling = !_actor->GetState(Actors::ActorState::CanJump);
		} else if (IsFrameOnGround(*_actor)) {
			if (!_heldInPlace) {
				// It landed, it's put on the ground by its frame again
				float offset;
				if (FindFrameGround(*_actor, offset)) {
					_actor->MoveInstantly(Vector2f(0.0f, offset), Actors::MoveType::Relative | Actors::MoveType::Force);
				}
				_actor->SetState(Actors::ActorState::ApplyGravitation, false);
				_actor->SetState(Actors::ActorState::CollideWithTileset, true);
				_actor->_speed = Vector2f::Zero;
				_obj->yPos = _actor->_pos.Y - PositionOffset;
				_obj->ySpeed = 0.0f;
				_obj->_synced.YPos = _obj->yPos;
				_obj->_synced.YSpeed = 0.0f;
				_heldInPlace = true;
			}
			falling = false;
		} else {
			// The ground under its frame is gone, it was pushed off a ledge or the ground was destroyed - it falls straight
			// down then, as in JJ2+, the ground its hitbox still touches by a corner doesn't hold it
			_actor->SetState(Actors::ActorState::ApplyGravitation, true);
			_actor->SetState(Actors::ActorState::CollideWithTileset, false);
			_heldInPlace = false;
			falling = true;
		}
		_obj->state = (falling ? sFALL : sSLEEP);
		_obj->_synced.State = _obj->state;
	}

	bool ScriptObjectHost::IsScriptedBullet() const
	{
		return _obj->_scriptedBullet;
	}

	bool ScriptObjectHost::IsStandInBullet() const
	{
		auto* shot = runtime_cast<Actors::Weapons::ShotBase>(_actor);
		return (_obj->_scriptedBullet && shot != nullptr && shot->GetSourceWeapon() == WeaponType::TNT);
	}

	void ScriptObjectHost::InitializeScriptedBullet(jjOBJ& obj, const jjOBJ& preset, Actors::ActorBase& actor, std::int8_t spreadSlot, bool facingOnly,
		float fireSpeed, float gunspotOffsetY, bool upward, float aimAngle, Vector2f ownerPos, float ownerSpeedX, bool facingLeft, bool replica, bool clientHits)
	{
		if (runtime_cast<Actors::Weapons::ShotBase>(&actor) == nullptr) {
			return;
		}
		obj._scriptedBullet = true;
		obj._replica = replica;
		obj._clientHits = clientHits;
		if (replica || clientHits) {
			// A copy only shows, what the server's one of a client hits is what the client saw it hit (see LevelScriptLoader::ApplyClientHit())
			actor.SetState(Actors::ActorState::CollideWithOtherActors, false);
		}
		// As JJ2+ fires it (measured): from where the player is, at the height of the gunspot, the speeds of the template the way the player
		// faces, an angled one by 0.98 of them across and 0.2 of them up or down
		constexpr float Across = 0.9795f;
		constexpr float Side = 0.2f;
		float facing = (facingLeft ? -1.0f : 1.0f);
		float slot = float(spreadSlot);
		float across = (spreadSlot != 0 ? Across : 1.0f);
		// Fired at a given speed, everything goes by it as much faster or slower
		float scale = (fireSpeed > 0.0f && preset.xSpeed != 0.0f ? fireSpeed / std::abs(preset.xSpeed) : 1.0f);
		Vector2f speed(preset.xSpeed * scale, preset.ySpeed * scale);
		Vector2f acc(preset.xAcc * scale, preset.yAcc * scale);
		obj.direction = std::int8_t(facing);
		obj.xSpeed = facing * speed.X * across;
		obj.xAcc = facing * acc.X * across;
		obj.ySpeed = speed.Y * across + slot * Side * speed.X;
		obj.yAcc = acc.Y * across + slot * Side * acc.X;
		obj.xPos = ownerPos.X;
		// The gunspot of the pose, 6 pixels higher standing as measured, lower crouching
		obj.yPos = ownerPos.Y + 1.0f + gunspotOffsetY;	// jjPLAYER::yPos is 1 px lower
		if (upward) {
			// As JJ2 fires up (MLLE turns its bullets the same): the speeds along the way it flies turned up, the vertical ones
			// of the template dropped (a sword stabs up by ySpeed -1), from the gunspot, 2/3 as far straight up
			if (!facingOnly) {
				obj.xSpeed = facing * slot * Side * speed.X;
				obj.xAcc = facing * slot * Side * acc.X;
				obj.ySpeed = -speed.X * across;
				obj.yAcc = -acc.X * across;
			}
			obj.xPos = actor._pos.X;
			if (spreadSlot == 0) {
				obj.counterEnd = std::uint8_t(obj.counterEnd * 2 / 3);
			}
			// The animation of a bullet flying up, if the template has one
			if (obj.special > 1 && !facingOnly) {
				obj.curAnim = std::int16_t(obj.special);
			}
		} else if (aimAngle >= 0.0f) {
			// Fired at an angle by a script (0 up, clockwise), the speeds of the template turned that way as measured in JJ2+ -
			// the vertical ones only count sideways (a sword stabs down by ySpeed 1)
			float x = std::sin(aimAngle), y = -std::cos(aimAngle);
			if (std::abs(x) < 0.0001f) {
				x = 0.0f;
				y = (y < 0.0f ? -1.0f : 1.0f);
			}
			obj.xSpeed = x * speed.X;
			obj.xAcc = x * acc.X;
			obj.ySpeed = std::abs(x) * speed.Y + y * speed.X;
			obj.yAcc = std::abs(x) * acc.Y + y * acc.X;
		}
		// These speeds go to the shot of the game in its first tick, it would give the bullet its own otherwise (an ice cloud
		// flew off by 7 pixels a tick instead of 1)
		obj._synced.PushSpeeds = true;
		// The speed of the player it takes along, 8 at most, in 1/65536 of a pixel (measured in JJ2+, swords spin by it)
		constexpr float PlayerSpeedToTicks = 60.0f / 70.0f;
		obj.set_var(7, std::int32_t(std::clamp(ownerSpeedX * PlayerSpeedToTicks, -8.0f, 8.0f) * 65536.0f));
		obj.xOrg = obj.xPos;
		obj.yOrg = obj.yPos;
		obj.counter = 0;
		// The one a script gave the template, as in JJ2+ (START otherwise)
		obj.state = preset.state;
	}

	bool ScriptObjectHost::RunBulletBehavior(std::uint32_t behavior, bool draw)
	{
		if (!IsScriptedBullet()) {
			if (behavior != aBULLET || runtime_cast<Actors::Weapons::TNT>(_actor) == nullptr) {
				return false;
			}
			// Laid TNT a script runs as a bullet, which counts its ticks and ends it (lightning rods)
			if (!_obj->_movedByBehavior) {
				_obj->state = sSTART;
				_obj->counter = 0;
			}
		}
		switch (behavior) {
			case aBULLET:
				RunBullet(draw);
				return true;
			case aPLAYERBULLET5:	// BEHAVIOR::RFBULLET
			case aPLAYERBULLETP5:
				RunBullet(draw, true);
				return true;
			case aEXPLOSION:
				if (!RunExplosion(_levelScripts, *_obj)) {
					Delete();
					return true;
				}
				FollowScriptMovement();
				_drawn |= draw;
				return true;
			case aTNT: {
				bool isShown;
				if (!RunTnt(_levelScripts, *_obj, *_actor, isShown)) {
					Delete();
					return true;
				}
				FollowScriptMovement();
				_drawn |= (draw && isShown);
				return true;
			}
			default:
				return false;
		}
	}

	bool ScriptObjectHost::IsBesideLevel(ILevelHandler* levelHandler, float x)
	{
		auto* tileMap = levelHandler->TileMap();
		return (tileMap != nullptr && (x < 0.0f || x >= float(tileMap->GetLevelBounds().X)));
	}

	bool ScriptObjectHost::RunBulletExplosion(LevelScriptLoader* levelScripts, jjOBJ& obj, bool isRocket)
	{
		// As measured in JJ2+, a frame in 8 ticks of the game, a rocket shines less every tick
		constexpr std::int32_t RocketLight = 18;

		std::uint32_t frameCount, firstFrame;
		if (!levelScripts->GetAnimationTables().GetAnimationFrames(std::uint32_t(std::max<std::int32_t>(std::int16_t(obj.killAnim), 0)), frameCount, firstFrame)) {
			return false;
		}
		if (obj.curAnim != std::int16_t(obj.killAnim)) {
			obj.curAnim = std::int16_t(obj.killAnim);
			if (isRocket || obj.frameID < 0 || std::uint32_t(obj.frameID) >= frameCount) {
				obj.frameID = 0;
			}
			if (isRocket) {
				obj.counter = 1;
			}
		} else {
			if ((levelScripts->GetRunningTick() & 7) == 0) {
				obj.frameID++;
			}
			if (isRocket) {
				obj.counter++;
			}
		}
		// It hits nothing more
		obj._playerHandling = hEXPLOSION;
		obj._playerHandlingSet = true;
		if (isRocket) {
			obj.light = std::int8_t(std::max<std::int32_t>(RocketLight - obj.counter, 0));
			obj.lightType = (obj.light > 1 ? lightBRIGHT : lightNONE);
		}
		if (obj.curAnim <= 0 || obj.frameID < 0 || std::uint32_t(obj.frameID) >= frameCount) {
			return false;
		}
		obj.curFrame = firstFrame + std::uint32_t(obj.frameID);
		return true;
	}

	bool ScriptObjectHost::RunExplosion(LevelScriptLoader* levelScripts, jjOBJ& obj)
	{
		// Measured in JJ2+, it goes on from the frame and the counter the object has
		std::uint32_t frameCount, firstFrame;
		if (obj.curAnim <= 0 || !levelScripts->GetAnimationTables().GetAnimationFrames(std::uint32_t(obj.curAnim), frameCount, firstFrame)) {
			return false;
		}
		obj.counter++;
		if ((obj.counter & 3) == 0) {
			obj.frameID++;
		}
		if (obj.frameID < 0 || std::uint32_t(obj.frameID) >= frameCount) {
			return false;
		}
		obj.curFrame = firstFrame + std::uint32_t(obj.frameID);
		return true;
	}

	bool ScriptObjectHost::RunTnt(LevelScriptLoader* levelScripts, jjOBJ& obj, Actors::ActorBase& actor, bool& isShown)
	{
		constexpr std::int32_t PreBlastTicks = 20;
		// Its light fades for 16 ticks after the blast
		constexpr std::int32_t LightTicks = 16;
		constexpr float TriggerReach = 64.0f;
		static constexpr float BlastRadius = 96.0f;

		ILevelHandler* levelHandler = actor._levelHandler;
		std::uint32_t frameCount = 0, firstFrame = 0;
		bool hasFrames = (obj.curAnim > 0 && levelScripts->GetAnimationTables().GetAnimationFrames(std::uint32_t(obj.curAnim), frameCount, firstFrame) && frameCount > 0);
		isShown = true;
		if (obj.state != sEXPLODE) {
			obj.state = sSLEEP;
			obj.counter++;
			if (obj.counter > obj.counterEnd) {
				obj.counter = 0;
				obj.state = sEXPLODE;
			} else if ((obj.counter & 3) == 0) {
				if (hasFrames) {
					obj.frameID = std::int8_t((std::uint32_t(obj.frameID) + 1) % frameCount);
				}
				AABBf reach(obj.xPos - TriggerReach, obj.yPos - TriggerReach, obj.xPos + TriggerReach, obj.yPos + TriggerReach);
				levelHandler->FindCollisionActorsByAABB(&actor, reach, [levelScripts, &obj](Actors::ActorBase* other) {
					jjOBJ* view = levelScripts->GetObjectView(other);
					if ((view != nullptr && view != &obj && view->_triggersTNT) || runtime_cast<Actors::Enemies::EnemyBase>(other) != nullptr) {
						obj.counter = 0;
						obj.state = sEXPLODE;
						return false;
					}
					return true;
				});
			}
			if (hasFrames) {
				obj.curFrame = firstFrame + std::uint32_t(obj.frameID) % frameCount;
			}
			return true;
		}

		obj.counter++;
		if (obj.counter < PreBlastTicks) {
			// It's drawn by its first frame until the blast (the original also shrinks it)
			if (hasFrames) {
				obj.curFrame = firstFrame;
			}
			return true;
		}
		if (obj.counter == PreBlastTicks && !obj._replica) {
			Actors::Explosion::Create(levelHandler, Vector3i(std::int32_t(obj.xPos), std::int32_t(obj.yPos), ILevelHandler::SpritePlaneZ + 2), Actors::Explosion::Type::Large);
			AABBf blast(obj.xPos - BlastRadius, obj.yPos - BlastRadius, obj.xPos + BlastRadius, obj.yPos + BlastRadius);
			levelHandler->FindCollisionActorsByAABB(&actor, blast, [&obj](Actors::ActorBase* other) {
				if (auto* enemy = runtime_cast<Actors::Enemies::EnemyBase>(other)) {
					Vector2f delta = Vector2f(obj.xPos, obj.yPos) - enemy->GetPos();
					float distanceSqr = delta.X * delta.X + delta.Y * delta.Y;
					if (distanceSqr < BlastRadius * BlastRadius && !enemy->GetState(Actors::ActorState::IsInvulnerable)) {
						enemy->DecreaseHealth(1 + std::int32_t((BlastRadius * BlastRadius - distanceSqr) * 8.0f / (BlastRadius * BlastRadius)));
					}
				}
				return true;
			});
		}
		isShown = false;
		obj._playerHandling = hEXPLOSION;
		obj._playerHandlingSet = true;
		obj.lightType = lightBRIGHT;
		obj.light = std::int8_t(std::max<std::int32_t>(PreBlastTicks + LightTicks + 1 - obj.counter, 0));
		return (obj.counter < PreBlastTicks + LightTicks);
	}

	void ScriptObjectHost::RunBullet(bool draw, bool isRocket)
	{
		// Measured in JJ2+, the acceleration doesn't make a bullet faster than this, only a rocket
		constexpr float MaxSpeed = 10.0f;
		// The smoke of a rocket, in the set AMMO
		constexpr std::uint32_t SmokeAnimation = 71;

		jjOBJ& obj = *_obj;
		if (obj.state == sSTART) {
			// It was fired the way the player faces already (see InitializeScriptedBullet())
			obj.state = (isRocket ? sROCKETFLY : sFLY);
			if (isRocket) {
				// It flies from the next tick on
				FollowScriptMovement();
				_drawn |= draw;
				return;
			}
		}
		if (obj.state == sKILL) {
			Delete();
			return;
		}

		if (IsBesideLevel(_actor->_levelHandler, obj.xPos)) {
			Delete();
			return;
		}

		auto& tables = _levelScripts->GetAnimationTables();
		if (obj.state == sEXPLODE) {
			bool starts = (obj.curAnim != std::int16_t(obj.killAnim));
			if (!RunBulletExplosion(_levelScripts, obj, isRocket)) {
				Delete();
				return;
			}
			if (isRocket && starts && !obj._replica) {
				// On the server, what it throws is told to the clients
				auto* shot = runtime_cast<Actors::Weapons::ShotBase>(_actor);
				Actors::Weapons::RFShot::BlastPlayers(_actor->_levelHandler, *_actor, Vector2f(obj.xPos, obj.yPos), shot != nullptr ? shot->GetOwner() : nullptr);
			}
		} else {
			// Not through jjMaskedPixel(), the bullet also flies outside of the scripts (see the update of the host)
			auto isMasked = [this, &obj]() {
				auto* tileMap = _actor->_levelHandler->TileMap();
				Tiles::TileCollisionParams params = { Tiles::TileDestructType::SuspendTiles, true };
				float x = float(std::int32_t(obj.xPos)), y = float(std::int32_t(obj.yPos));
				return (tileMap != nullptr && !tileMap->IsTileEmpty(AABBf(x, y, x, y), params));
			};
			bool ends = (obj.counter > obj.counterEnd || isMasked());
			if (!ends || isRocket) {
				// With the speed of the player it took along, which the acceleration uses up (measured in JJ2+)
				std::int32_t carried = obj.get_var(7);
				obj.xPos += obj.xSpeed + float(carried) / 65536.0f;
				obj.yPos += obj.ySpeed;
				if (isRocket) {
					obj.xSpeed += obj.xAcc;
					obj.ySpeed += obj.yAcc;
				} else {
					if (carried != 0 && obj.xAcc != 0.0f) {
						std::int32_t step = std::int32_t(std::abs(obj.xAcc) * 65536.0f);
						obj.set_var(7, carried > 0 ? std::max<std::int32_t>(carried - step, 0) : std::min<std::int32_t>(carried + step, 0));
					}
					if (obj.xAcc != 0.0f && std::abs(obj.xSpeed) < MaxSpeed) {
						obj.xSpeed = std::clamp(obj.xSpeed + obj.xAcc, -MaxSpeed, MaxSpeed);
					}
					if (std::abs(obj.ySpeed) > std::abs(obj.xSpeed)) {
						// One fired up isn't faster either
						if (std::abs(obj.ySpeed) < MaxSpeed) {
							obj.ySpeed = std::clamp(obj.ySpeed + obj.yAcc, -MaxSpeed, MaxSpeed);
						}
					} else {
						obj.ySpeed += obj.yAcc;
					}
				}
			}
			if (ends) {
				obj.state = sEXPLODE;
				obj.counter = 1;
				obj.lightType = lightNONE;
			} else {
				obj.counter++;
				std::int32_t ammoSet;
				if (isRocket && obj.counter > 8 && (obj.counter & 7) == 0 && (ammoSet = AnimationTables::GetSetID(mAMMO, _levelScripts->IsTSF())) >= 0) {
					// Every machine makes its own smoke as it runs its own bullet
					LevelScriptLoader::EffectScope effectScope(_levelScripts, &obj);
					_levelScripts->AddExplosion(obj.xPos, obj.yPos, std::int16_t(tables.GetFirstAnim(ammoSet) + SmokeAnimation));
				}
			}
			// A frame in 4 ticks
			std::uint32_t frameCount, firstFrame;
			if (obj.curAnim > 0 && tables.GetAnimationFrames(std::uint32_t(obj.curAnim), frameCount, firstFrame) && frameCount > 0) {
				obj.frameID = std::int8_t((obj.counter / 4) % std::int32_t(frameCount));
				obj.curFrame = firstFrame + std::uint32_t(obj.frameID);
			}
		}

		FollowScriptMovement();
		if (draw) {
			_drawn = true;
		}
	}
	void ScriptObjectHost::RunElectroBullet(bool draw)
	{
		// As JJ2+ has it: FLY, moved by its speeds and the speed it took along (`var[7]`), gone when the counter is past 54 - the
		// sparks of a ring about it that grows (a spark at a point in 4) go from color 86 to 80, moved by `var[2]`
		jjOBJ& obj = *_obj;
		FollowScriptMovement();
		if (obj.state == sEXPLODE) {
			Delete();
			return;
		}
		if (obj.state == sSTART) {
			obj.state = sFLY;
		}
		if (++obj.counter > 54) {
			obj.state = sEXPLODE;
		}
		obj.xSpeed += obj.xAcc;
		obj.xPos += float(obj.get_var(7)) / 65536.0f + obj.xSpeed;
		obj.ySpeed += obj.yAcc;
		obj.yPos += obj.ySpeed;

		float radius = float(obj.counter * 8 + 64) / 64.0f;
		std::int32_t color = obj.get_var(2);
		for (std::int32_t i = 0; i < 8; i++) {
			if (Random().Next(0, 4) != 0) {
				continue;
			}
			float angle = float(i) * fTwoPi / 8.0f;
			Vector2f offset(std::cos(angle) * radius, std::sin(angle) * radius);
			if (jjPARTICLE* spark = _levelScripts->AddScriptParticle(particleSPARK)) {
				spark->xPos = obj.xPos + offset.X;
				spark->yPos = obj.yPos + offset.Y;
				spark->xSpeed = offset.X / 4.0f;
				spark->ySpeed = offset.Y / 4.0f;
				std::uint8_t* data = spark->GENERIC.raw;
				data[0] = std::uint8_t(86 + color);
				data[1] = std::uint8_t(80 + color);
				data[2] = std::uint8_t(-1);
			}
		}
		if (draw) {
			_drawn = true;
		}
	}

	void ScriptObjectHost::RunSpikeBall(bool draw)
	{
		// As JJ2+ has it: one made by another object than a uterus is gone, one of a uterus stays where it is (its crab falls
		// in a state it doesn't know), one of none falls in STATE::HIT and bounces at half its speed, never sideways
		constexpr float Gravity = 0.125f;
		jjOBJ& obj = *_obj;
		FollowScriptMovement();
		if (obj.state == sKILL) {
			Delete();
			return;
		}
		if (obj.state == sDEACTIVATE) {
			Deactivate();
			return;
		}
		bool byUterus = false;
		if (obj.get_creatorType() == cOBJECT && obj.get_creatorID() > 0) {
			jjOBJ* creator = _levelScripts->GetObjectById(obj.get_creatorID());
			byUterus = (creator != nullptr && creator->eventID == aUTERUS);
			if (creator != nullptr) {
				creator->Release();
			}
			if (!byUterus) {
				Delete();
				return;
			}
		}
		if (obj.state == sFREEZE) {
			if (obj.freeze > 0) {
				obj.freeze--;
			}
			if (obj.freeze == 0) {
				obj.state = obj.oldState;
			}
		} else if (!byUterus) {
			if (obj.state == sSTART) {
				obj.state = sHIT;
			}
			if (obj.state == sHIT) {
				obj.ySpeed += (obj.yPos > _actor->_levelHandler->GetWaterLevel() ? Gravity * 0.25f : Gravity);
				float dy = obj.ySpeed;
				auto* tileMap = _actor->_levelHandler->TileMap();
				Tiles::TileCollisionParams params = { Tiles::TileDestructType::None, true };
				float x = std::floor(obj.xPos), y = std::floor(obj.yPos + 8.0f);
				if (tileMap != nullptr && !tileMap->IsTileEmpty(AABBf(x, y, x, y), params)) {
					dy = -obj.ySpeed;
					obj.ySpeed = -0.5f * obj.ySpeed;
				}
				obj.yPos += dy;
				obj.set_var(2, 0);
			}
		}
		std::uint32_t frameCount = 0, firstFrame = 0;
		if (obj.curAnim > 0 && _levelScripts->GetAnimationTables().GetAnimationFrames(std::uint32_t(obj.curAnim), frameCount, firstFrame) && frameCount > 0) {
			obj.curFrame = firstFrame;
		}
		if (draw) {
			_drawn = true;
		}
	}

	bool ScriptObjectHost::IsTarget() const
	{
		// Homing shots go after what a script left a target, and never after what collides with nothing
		if (_obj->_playerHandlingSet && (_obj->_playerHandling == hPARTICLE || _obj->_playerHandling == hDYING || _obj->_playerHandling == hSPECIALDONE)) {
			return false;
		}
		return (!_obj->_isTargetSet || _obj->_isTarget);
	}

	void ScriptObjectHost::CollideAsBehaviorDoes()
	{
		// A boss of the game collides only once activated, the behavior decides when it's there (it shows up or not)
		if (!_actor->GetState(Actors::ActorState::CollideWithOtherActors)) {
			_actor->SetState(Actors::ActorState::CollideWithOtherActors, true);
		}
		FollowScriptMovement();
	}

	void ScriptObjectHost::FollowScriptMovement()
	{
		if (_actor->GetState(Actors::ActorState::ApplyGravitation)) {
			_actor->SetState(Actors::ActorState::ApplyGravitation | Actors::ActorState::CollideWithTileset, false);
		}
		_actor->_speed = Vector2f::Zero;
		_obj->_movedByBehavior = true;
		_obj->_synced.XSpeed = _obj->xSpeed;
		_obj->_synced.YSpeed = _obj->ySpeed;
		if (_obj->_synced.SkinOffsetY != 0.0f) {
			// Placed by its frame from now on (see GetSkinOffsetY()), where the behavior put it
			_obj->_synced.SkinOffsetY = 0.0f;
			_actor->MoveInstantly(Vector2f(_obj->xPos + PositionOffset, _obj->yPos + PositionOffset), Actors::MoveType::Absolute | Actors::MoveType::Force);
			_obj->_synced.XPos = _obj->xPos;
			_obj->_synced.YPos = _obj->yPos;
		}
	}

	void ScriptObjectHost::Draw()
	{
		_drawFrame = true;
	}

	bool ScriptObjectHost::NeedsHost(const jjOBJ& obj)
	{
		// Also a behavior of the game the object doesn't know itself (one that ends it, walking)
		std::uint32_t behaviorId = obj.behavior.behaviorId;
		bool ending = (obj.behavior.function == nullptr && obj.behavior.object == nullptr &&
			(behaviorId == aUNKNOWN || behaviorId == aEXPLOSION || behaviorId == BehaviorExplosion2 || behaviorId == BehaviorWalkingEnemy));
		return (obj.behavior.function != nullptr || obj.behavior.object != nullptr || ending || obj._skinAnim > 0 ||
			obj._scriptedCollisions || obj._playerHandlingSet || obj._bulletHandlingSet || obj.HasScriptLight() ||
			(obj._isTargetSet && !obj._isTarget));
	}

	void ScriptObjectHost::UpdateSkin(jjOBJ& obj)
	{
		if (obj.curAnim != obj._synced.CurAnim) {
			// The animation of the object of the game shows its own frames again, any other one is shown in their place
			obj._skinAnim = (obj.curAnim > 0 && obj.curAnim != obj._synced.NativeAnim ? obj.curAnim : 0);
			obj._synced.CurAnim = obj.curAnim;
			obj._ownFrame = false;
		}
	}

	void ScriptObjectHost::DrawFrame(LevelScriptLoader* levelScripts, const jjOBJ& obj, float offsetY, bool translucent)
	{
		if (ContentResolver::Get().IsHeadless() && !levelScripts->IsRecordingObjectDraws()) {
			return;
		}
		// Frozen or just hit as the game draws the objects, in the sprite layer - `freeze` of a bullet is how long it freezes
		bool frozen = (obj.freeze != 0 && obj._playerHandling != hPLAYERBULLET && obj._playerHandling != hENEMYBULLET && obj._playerHandling != hEXPLOSION);
		std::uint32_t mode = (frozen ? spriteType_FROZEN : (obj.justHit != 0 ? spriteType_SINGLECOLOR : spriteType_NORMAL));
		if (mode == spriteType_NORMAL && obj.state == sEXPLODE && (obj._playerHandling == hPLAYERBULLET || obj._playerHandling == hENEMYBULLET || obj._playerHandling == hEXPLOSION)) {
			// JJ2 draws the explosions of bullets translucent
			mode = spriteType_TRANSLUCENT;
		}
		if (translucent && mode == spriteType_NORMAL) {
			mode = spriteType_TRANSLUCENT;
		}
		std::uint8_t param = 15;
		switch (obj.eventID) {
			case aREDGEM: case aGREENGEM: case aBLUEGEM: case aPURPLEGEM: case aSUPERREDGEM: case aREDGEMTEMP:
			case aRECTREDGEM: case aRECTGREENGEM: case aRECTBLUEGEM:
				// A gem in its color, as the behavior of the game draws it (skulls made of gems) - without a color as it is (a
				// floppy disk a script made of a gem)
				if (mode == spriteType_NORMAL && obj._vars[0] != 0) {
					mode = spriteType_GEM;
					param = std::uint8_t(obj._vars[0] - 1);
				}
				break;
		}
		// A bullet whose `special` is 1 is turned the way it flies (lasers fired up)
		std::int32_t angle = 0;
		if (obj.special == 1 && (obj._playerHandling == hPLAYERBULLET || obj._playerHandling == hENEMYBULLET) && (obj.xSpeed != 0.0f || obj.ySpeed != 0.0f)) {
			angle = std::int32_t(std::lround(std::atan2(-obj.ySpeed, std::abs(obj.xSpeed)) * 512.0f / fPi));
			if (obj.direction < 0) {
				angle = -angle;
			}
		}
		if (levelScripts->IsRecordingObjectDraws()) {
			ObjectDraw recorded = ObjectDraw::Make(ObjectDraw::KindType::Frame, obj.xPos, obj.yPos + offsetY, obj.curFrame, mode, param, 4);
			recorded.Direction = obj.direction;
			recorded.Angle = angle;
			recorded.ModePalette = (mode == spriteType_GEM);
			levelScripts->RecordObjectDraw(Death::move(recorded));
		}
		if (ContentResolver::Get().IsHeadless()) {
			return;
		}
		std::int32_t cell = 0;
		auto* graphics = levelScripts->GetAnimationTables().ResolveFrame(obj.curFrame, cell);
		if (graphics == nullptr) {
			return;
		}
		ScriptWorldCanvas::SpriteDraw draw = { graphics, cell, obj.xPos, obj.yPos + offsetY, obj.direction, 1.0f, 1.0f, angle, mode, param,
			levelScripts->GetLayerDrawZ(4), (mode == spriteType_GEM ? levelScripts->GetSpritePaletteOffset(mode, param) : 0) };
		levelScripts->GetWorldCanvas().AddSprite(draw);
	}

	class ScriptObjectHost::UpsideDownOverride : public Actors::IActorUpdateOverride
	{
	public:
		void OnUpdate(Actors::ActorBase* actor, float timeMult) override
		{
			if (!_hung) {
				_hung = true;
				HangFromCeiling(*actor);
			}
			RunNativeUpdate(*actor, timeMult);
		}

		bool IsDrawn() const override
		{
			return true;
		}

		bool OnUpdateHitbox(Actors::ActorBase* actor) override
		{
			// The object makes its own hitbox in here, which is then flipped
			if (_inHitbox) {
				return false;
			}
			_inHitbox = true;
			UpdateUpsideDownHitbox(*actor);
			_inHitbox = false;
			return true;
		}

	private:
		bool _hung = false;
		bool _inHitbox = false;
	};

	bool ScriptObjectHost::IsUpsideDown(std::int8_t direction)
	{
		// The sign flips it horizontally, the next bit vertically when it differs from the sign (see DrawSpriteFrame())
		std::uint8_t bits = std::uint8_t(direction);
		return (((bits & 0x80) != 0) != ((bits & 0x40) != 0));
	}

	void ScriptObjectHost::TurnUpsideDown(Actors::ActorBase& actor)
	{
		actor._renderer.SetFlippedY(true);
		if (runtime_cast<Actors::SolidObjectBase>(&actor) == nullptr || actor.GetUpdateOverride() != nullptr) {
			return;
		}
		// Only solid objects stand on the ground by themselves, they stick to the ceiling instead
		actor.SetState(Actors::ActorState::ApplyGravitation, false);
		actor._speed = Vector2f::Zero;
		actor.SetUpdateOverride(std::make_unique<UpsideDownOverride>());
	}

	void ScriptObjectHost::HangFromCeiling(Actors::ActorBase& actor)
	{
		// As JJ2+ puts it on the ground (see FindFrameGround()), upside down - up until the pixel right above the top of
		// its hitbox is masked, in the column of its position (one-way tiles are no ceiling)
		auto* tileMap = actor._levelHandler->TileMap();
		if (tileMap == nullptr) {
			return;
		}
		actor.OnUpdateHitbox();
		Tiles::TileCollisionParams params = { Tiles::TileDestructType::None, false };
		float x = std::floor(actor._pos.X);
		float top = std::floor(actor.AABBInner.T);
		auto isMasked = [&](float y) {
			return !tileMap->IsTileEmpty(AABBf(x, y, x, y), params);
		};

		constexpr std::int32_t MaxDistance = 16 * Tiles::TileSet::DefaultTileSize;
		std::int32_t shift = 0;
		if (isMasked(top)) {
			// Out of the ceiling it's in
			while (shift < Tiles::TileSet::DefaultTileSize && isMasked(top + float(shift))) {
				shift++;
			}
		} else {
			while (shift > -MaxDistance && !isMasked(top + float(shift - 1))) {
				shift--;
			}
			if (shift <= -MaxDistance) {
				// No ceiling above it
				shift = 0;
			}
		}
		if (shift != 0) {
			actor.MoveInstantly(Vector2f(0.0f, float(shift)), Actors::MoveType::Relative | Actors::MoveType::Force);
		}
	}

	void ScriptObjectHost::RunNativeUpdate(Actors::ActorBase& actor, float timeMult)
	{
		actor.OnUpdate(timeMult);
	}

	void ScriptObjectHost::UpdateUpsideDownHitbox(Actors::ActorBase& actor)
	{
		// The object may have no hitbox yet (no animation), the one it has is flipped already then
		const AABBf previous = actor.AABBInner;
		actor.AABBInner = AABBf(FLT_MAX, FLT_MAX, FLT_MAX, FLT_MAX);
		actor.OnUpdateHitbox();
		if (actor.AABBInner.T == FLT_MAX) {
			actor.AABBInner = previous;
			return;
		}
		float y = actor._pos.Y;
		float top = 2.0f * y - actor.AABBInner.B;
		actor.AABBInner.B = 2.0f * y - actor.AABBInner.T;
		actor.AABBInner.T = top;
	}

	void ScriptObjectHost::Delete()
	{
		DeleteActor(*_actor);
	}

	void ScriptObjectHost::Deactivate()
	{
		if (_obj->get_creatorType() == cLEVEL) {
			DeactivateActor(*_actor);
		} else {
			DeleteActor(*_actor);
		}
	}

	void ScriptObjectHost::PullFromActor(LevelScriptLoader* levelScripts, jjOBJ& obj, Actors::ActorBase& actor, bool withAnimation)
	{
		obj.xPos = actor._pos.X - PositionOffset;
		obj.yPos = GetRestingY(actor) - PositionOffset;
		if (obj._delayedOrigin) {
			// Its origin is where it is until it first stands on the ground
			obj.xOrg = obj.xPos;
			obj.yOrg = obj.yPos;
			if (actor.GetState(Actors::ActorState::CanJump)) {
				obj._delayedOrigin = false;
			}
		}
		if (!obj._movedByBehavior) {
			obj.xSpeed = actor._speed.X;
			obj.ySpeed = actor._speed.Y;
			if (auto* solid = runtime_cast<Actors::SolidObjectBase>(&actor); solid != nullptr && solid->Movable) {
				// Pushed by a step of its own, JJ2+ tells it by the speed in px per tick (scripts push boxes faster by it)
				float push = solid->GetPushSpeedX();
				obj.xSpeed = (push > 0.0f ? 0.375f : (push < 0.0f ? -0.375f : 0.0f));
			}
		}
		if (obj.direction == 0 || (obj.direction < 0) != actor.IsFacingLeft()) {
			// Only the side it faces is of the game, the other bits a script gave it stay (0x40 draws it upside down, the
			// leaves of growing trees)
			obj.direction = (actor.IsFacingLeft() ? -1 : 1);
		}
		if (obj._synced.Energy > 0 || actor._health != 1) {
			// The game keeps 1 of the energy a script took away (see PushToActor())
			obj.energy = std::int8_t(std::clamp<std::int32_t>(actor._health, INT8_MIN, INT8_MAX));
		}
		if (obj.energy < obj._synced.Energy && obj.energy > 0) {
			// Hit by something of the game, it flashes for 5 ticks as JJ2 makes it
			obj.justHit = 5;
		}
		if (auto* enemy = runtime_cast<Actors::Enemies::EnemyBase>(&actor)) {
			obj.points = std::uint16_t(std::min<std::uint32_t>(enemy->GetScoreValue(), UINT16_MAX));
			obj._synced.Points = obj.points;
		}
		auto* uterus = runtime_cast<Actors::Bosses::Uterus>(&actor);
		if (uterus != nullptr && !actor.GetState(Actors::ActorState::IsDestroyed)) {
			// As BEHAVIOR::UTERUS: START waiting, FLY shielded, ATTACK dropping a crab, EXTRA without the shield, DONE while it dies
			// (it's never KILL, the level ends after its death) - a state a script gave it otherwise is its own
			if (IsUterusState(obj.state)) {
				obj.state = uterus->GetLegacyState();
				obj.counter = uterus->GetLegacyCounter();
			}
		} else if (actor._health <= 0 || actor.GetState(Actors::ActorState::IsDestroyed)) {
			obj.state = sKILL;
			if (actor._health <= 0 && obj._host == nullptr && obj._lingerUntilTick == INT32_MIN && obj.behavior.function == nullptr &&
				obj.behavior.object == nullptr && runtime_cast<Actors::Collectibles::CollectibleBase>(&actor) != nullptr) {
				// Collected, it's a sparkle for 7 frames of 8 ticks as measured in JJ2+, still there for the scripts (they delete the
				// events of the gems that are gone by it, so a checkpoint doesn't bring them back)
				obj.behavior = BehaviorExplosion2;
				obj._playerHandling = hEXPLOSION;
				obj._lingerUntilTick = (levelScripts->GetGameTick() | 7) + 1 + 48;
			}
		} else if (auto* scenery = runtime_cast<ScriptSceneryObject>(&actor)) {
			if (scenery->IsCollapsing()) {
				obj.state = sEXTRA;
			} else if (scenery->IsBroken()) {
				obj.state = sDONE;
			}
		} else if (auto* platform = runtime_cast<Actors::Solid::MovingPlatform>(&actor)) {
			obj.set_var(1, platform->GetEventSpeed());
		} else if (auto* bumper = runtime_cast<Actors::Solid::PinballBumper>(&actor)) {
			// As BEHAVIOR::BUMP has it: ACTION the update it throws a player, `var[0]` is which, BOUNCE until it can again
			// (ghost bumpers release the ghost then), it sleeps otherwise
			if (bumper->GetCooldown() > 0.0f) {
				if (obj.state != sACTION && obj.state != sBOUNCE) {
					obj.state = sACTION;
					std::int32_t playerIndex = 0;
					float nearest = FLT_MAX;
					for (auto* player : actor._levelHandler->GetPlayers()) {
						float distance = (player->GetPos() - actor._pos).SqrLength();
						if (distance < nearest) {
							nearest = distance;
							playerIndex = levelScripts->GetScriptPlayerID(player);
						}
					}
					obj.set_var(0, playerIndex);
				} else {
					obj.state = sBOUNCE;
				}
			} else if (obj.state == sACTION || obj.state == sBOUNCE || obj.state == sSTILL) {
				obj.state = sSLEEP;
			}
		} else if (auto* spring = runtime_cast<Actors::Environment::Spring>(&actor)) {
			// As measured in JJ2+: STATE::SPRING while it shows the launch, it sleeps otherwise
			if (obj.state == sSLEEP || obj.state == sSPRING || obj.state == sSTILL) {
				obj.state = (GetSpringBounceFrame(spring) >= 0 ? sSPRING : sSLEEP);
			}
		} else if (auto* collectible = runtime_cast<Actors::Collectibles::CollectibleBase>(&actor)) {
			// A pickup of JJ2 floats where it was placed, one an object makes (or one shot down) falls - scripts delete the coins
			// made by none in any other state
			// Only where the behavior of the game runs it, a behavior of a script starts and stays in its own states (puppets
			// made of pickups of the game)
			bool gameBehavior = ((obj.behavior.function == nullptr && obj.behavior.object == nullptr) ||
				(obj._host != nullptr && obj._host->_isRunningOwnBehavior));
			bool runsOwnBehavior = (obj._host != nullptr && obj._host->_isRunningOwnBehavior);
			if (obj.state == sSTART && gameBehavior) {
				// A behavior a script gives it after it's made still starts it (see CallScriptBehavior())
				obj._startPending = !runsOwnBehavior;
			} else if (runsOwnBehavior) {
				obj._startPending = false;
			}
			if (((obj.state == sSTART || obj.state == sSTILL) && gameBehavior) || obj.state == sFLOAT || obj.state == sFLOATFALL) {
				obj.state = (collectible->_untouched ? sFLOAT : sFLOATFALL);
			}
			if (auto* food = runtime_cast<Actors::Collectibles::FoodCollectible>(collectible)) {
				// Drunk or eaten as the food of its event, which a script may change (hot cocoa made of tacos), as measured in the original
				food->SetDrinkable(obj.eventID == aCOKE || obj.eventID == aPEPSI || obj.eventID == aMILK);
			}
		} else if (auto* bat = runtime_cast<Actors::Enemies::Bat>(&actor)) {
			// As BEHAVIOR::BAT: hangs STILL, takes off in TURN and flies in FLY
			if (obj.state == sSTART || obj.state == sSTILL || obj.state == sTURN || obj.state == sFLY || obj.state == sWALK) {
				switch (bat->GetBatState()) {
					case Actors::Enemies::Bat::BatState::Hanging: obj.state = sSTILL; break;
					case Actors::Enemies::Bat::BatState::Waking: obj.state = sTURN; break;
					case Actors::Enemies::Bat::BatState::Flying: obj.state = sFLY; break;
				}
			}
			if (!obj._movedByBehavior) {
				// It flies by a vertical speed of its own (scripts chase players only while it's not 0), as the original
				obj.ySpeed = (bat->GetBatState() == Actors::Enemies::Bat::BatState::Flying ? bat->GetSpeedPerTickY() : 0.0f);
			}
		} else if (auto* bee = runtime_cast<Actors::Enemies::Bee>(&actor)) {
			// As BEHAVIOR::BEE: IDLE about its origin, ATTACK counting `counter` down, FLY back (totems keep attacking)
			if (obj.state == sSTART || obj.state == sSTILL || obj.state == sWALK || obj.state == sIDLE || obj.state == sATTACK || obj.state == sFLY) {
				obj.state = std::int8_t(bee->GetLegacyState());
			}
			obj.counter = bee->GetLegacyCounter();
			Vector2f origin = bee->GetOriginPos();
			obj.xOrg = origin.X - PositionOffset;
			obj.yOrg = origin.Y - PositionOffset;
		} else if (auto* rapier = runtime_cast<Actors::Enemies::Rapier>(&actor)) {
			// As BEHAVIOR::RAPIER: FLOAT about xOrg and yOrg, FLY attacking by the step in `var[5]` - a script moves the origin (a
			// ghost sends it at a player) and keeps it flying, a state a script gave it otherwise is its own
			if (obj.state == sSTART || obj.state == sSTILL || obj.state == sWALK || obj.state == sFLOAT || obj.state == sFLY) {
				obj.state = rapier->GetLegacyState();
			}
			obj.set_var(5, rapier->GetLegacyStep());
			obj.counter = rapier->GetLegacyCounter();
			Vector2f origin = rapier->GetOriginPos();
			obj.xOrg = origin.X - PositionOffset;
			obj.yOrg = origin.Y - PositionOffset;
		} else if (auto* ambientSound = runtime_cast<Actors::Environment::AmbientSound>(&actor)) {
			// The volume of an ambient sound is `var[1]` in JJ2, scripts set it on ones they make
			obj.set_var(1, ambientSound->GetVolume());
		} else if (auto* checkpoint = runtime_cast<Actors::Environment::Checkpoint>(&actor)) {
			// As BEHAVIOR::CHECKPOINT: SLEEP until a player touches it, ACTION while it turns, DONE then - a state a script gave
			// it otherwise is its own (one done that a script stopped)
			if (obj.state == sSTART || obj.state == sSTILL || obj.state == sSLEEP || obj.state == sACTION || obj.state == sDONE) {
				obj.state = (!checkpoint->IsActivated() ? sSLEEP : (checkpoint->IsActivating() ? sACTION : sDONE));
			}
		} else if (auto* hatter = runtime_cast<Actors::Enemies::MadderHatter>(&actor)) {
			// As BEHAVIOR::HATTER: WALK, FIRE while it attacks (scripts make it attack by it) - a state a script gave it otherwise
			// is its own
			if (obj.state == sSTART || obj.state == sSTILL || obj.state == sWALK || obj.state == sFIRE || obj.state == sEXTRA) {
				obj.state = (hatter->IsAttacking() ? sFIRE : sWALK);
			}
		} else if (auto* bubba = runtime_cast<Actors::Bosses::Bubba>(&actor)) {
			// As BEHAVIOR::BUBBA: IDLE choosing, JUMP, FALL, EXTRA landing, ATTACK, ROTATE - a state a script gave it otherwise
			// is its own (summoning totems)
			if (IsBubbaState(obj.state)) {
				obj.state = std::int8_t(bubba->GetLegacyState());
			}
		} else if (auto* dragonfly = runtime_cast<Actors::Enemies::Dragonfly>(&actor)) {
			// As BEHAVIOR::DRAGONFLY: IDLE, FLY to the player, FLOAT by the player, ATTACK and STOP on the way home - a state a
			// script gave it otherwise is its own (a dragonfly eating a grub)
			if (IsDragonflyState(obj.state)) {
				obj.state = std::int8_t(dragonfly->GetLegacyState());
			}
		} else if (auto* doggy = runtime_cast<Actors::Enemies::Doggy>(&actor)) {
			// Shot, it dashes in STATE::ACTION as JJ2+ has it (zombie dogs show their attack then)
			if (doggy->IsAttacking()) {
				if (obj.state == sWALK || obj.state == sSTILL) {
					obj.state = sACTION;
				}
			} else if (obj.state == sACTION) {
				obj.state = sWALK;
			}
		} else if (auto* vine = runtime_cast<Actors::Environment::SwingingVine>(&actor)) {
			// The swing of the vine is the swing of JJ2, the object is at its end there, and the frame isn't the vine's
			std::int32_t length, position, speed;
			vine->GetSwing(length, position, speed);
			bool swingChanged = (obj.get_var(1) != length || obj.get_var(2) != position || obj.get_var(3) != speed);
			obj.set_var(1, length);
			obj.set_var(2, position);
			obj.set_var(3, speed);
			if (swingChanged) {
				SetVineEnd(obj);
			} else {
				// Where the behavior left it, as in JJ2+ - a trapeze swings two vines a tick and carries the player by how far it moved
				obj.xPos = obj._synced.XPos;
				obj.yPos = obj._synced.YPos;
			}
			withAnimation = false;
		}
		bool frozen = (actor._frozenTimeLeft > 0.0f);
		if (runtime_cast<Actors::Weapons::ShotBase>(&actor) == nullptr) {
			// Frozen by the game, as JJ2+ freezes an object: `freeze` ticks long, in STATE::FREEZE until it thaws
			obj.freeze = std::uint8_t(frozen ? std::clamp<std::int32_t>(std::int32_t(std::lround(actor._frozenTimeLeft * 70.0f / 60.0f)), 1, UINT8_MAX) : 0);
			if (obj.state != sKILL && runtime_cast<Actors::Solid::MovingPlatform>(&actor) == nullptr) {
				if (frozen && obj.state != sFREEZE) {
					obj.oldState = obj.state;
					obj.state = sFREEZE;
				} else if (!frozen && obj.state == sFREEZE && obj._synced.Freeze > 0) {
					obj.state = obj.oldState;
				}
			}
			obj._synced.Freeze = obj.freeze;
		}

		obj._synced.XPos = obj.xPos;
		obj._synced.YPos = obj.yPos;
		obj._synced.XSpeed = obj.xSpeed;
		obj._synced.YSpeed = obj.ySpeed;
		obj._synced.Direction = obj.direction;
		obj._synced.Energy = obj.energy;
		obj._synced.State = obj.state;

		if (withAnimation) {
			// The frame of the animation the object shows, or of the one a script gave it in its place, of the same position
			auto& tables = levelScripts->GetAnimationTables();
			std::uint32_t nativeAnim = tables.FindAnimationOfGraphics(actor._renderer.FrameSource);
			std::uint32_t shownAnim = (obj._skinAnim > 0 ? std::uint32_t(obj._skinAnim) : nativeAnim);
			std::uint32_t frameCount, firstFrame;
			obj._synced.LongerAnim = false;
			bool hasFrames = (shownAnim != 0 && tables.GetAnimationFrames(shownAnim, frameCount, firstFrame) && frameCount > 0);
			if (hasFrames && obj._ownFrame && obj.curFrame >= firstFrame && obj.curFrame < firstFrame + frameCount) {
				// A frame of the animation after all, it animates as the object of the game does
				obj._ownFrame = false;
			}
			if (hasFrames && !obj._ownFrame) {
				std::uint32_t position = std::uint32_t(std::max<std::int32_t>(actor._renderer.CurrentFrame, 0));
				std::int32_t age = levelScripts->GetGameTick() - levelScripts->GetObjectSpawnTick(obj.objectID);
				bool byAge = true;
				bool sparks = false;
				if (auto* spring = runtime_cast<Actors::Environment::Spring>(&actor)) {
					// BEHAVIOR::SPRING animates once per launch, then rests on the first frame
					position = std::uint32_t(std::max<std::int32_t>(GetSpringBounceFrame(spring), 0));
					byAge = false;
				} else if (shownAnim != nativeAnim && actor._renderer.FrameCount <= 1) {
					// The object of the game doesn't animate, nor does the behavior of JJ2 (crates), the frame stays where a script
					// set it (gifts open only once they break)
					position = std::uint32_t(std::max<std::int32_t>(obj.frameID, 0));
					byAge = false;
				} else if (shownAnim != nativeAnim) {
					// A behavior of JJ2 counts the frames itself, however many the animation has: a walking lizard of JJ2+ in a
					// skin of a script shows the next frame every 8 ticks (measured), from the first one when it's made - which
					// putOnGround() of a script measures from; a pickup every 4 ticks, as the gems of JJ2+; BEHAVIOR::SPARK every
					// 6 ticks, whatever frame the script chose before it ran (ghosts made of fat chicks)
					sparks = (runtime_cast<Actors::Enemies::Sparks>(&actor) != nullptr);
					const std::int32_t ticksPerFrame = (runtime_cast<Actors::Collectibles::CollectibleBase>(&actor) != nullptr ? 4 : (sparks ? 6 : 8));
					position = std::uint32_t(std::max<std::int32_t>(age, 0) / ticksPerFrame);
				} else if (std::int32_t(frameCount) > actor._renderer.FrameCount && actor._renderer.FrameCount > 0 && actor._renderer.AnimDuration > 0.0f) {
					// A script made the animation longer than the graphics of the game have frames (skulls of 16
					// are gems of 8), all of them follow each other as fast as those of the game, the frame is drawn as it is
					float ticksPerFrame = std::max(actor._renderer.AnimDuration / actor._renderer.FrameCount * 70.0f, 1.0f);
					position = std::uint32_t(float(std::max<std::int32_t>(age, 0)) / ticksPerFrame);
					obj._synced.LongerAnim = true;
				} else {
					byAge = false;
				}
				if (byAge) {
					// The frames count on from where a behavior set `frameID` (series of skulls start each at another)
					std::int32_t base = std::int32_t(position % frameCount);
					if (sparks && !frozen) {
						// BEHAVIOR::SPARK sets the frame itself in every tick
						obj._framePhase = 0;
					} else if (obj._synced.CurAnim == std::int16_t(shownAnim) && (frozen || obj.frameID != std::int8_t(obj._synced.CurFrame - firstFrame))) {
						// A frozen one stays in its frame
						obj._framePhase = std::int8_t(obj.frameID - base);
					}
					position = std::uint32_t(((base + obj._framePhase) % std::int32_t(frameCount) + std::int32_t(frameCount)) % std::int32_t(frameCount));
				}
				position %= frameCount;
				obj.curAnim = std::int16_t(shownAnim);
				obj.frameID = std::int8_t(position);
				obj.curFrame = firstFrame + position;
				if (runtime_cast<Actors::Solid::PinballBumper>(&actor) != nullptr && (obj.state == sACTION || obj.state == sBOUNCE)) {
					// BEHAVIOR::BUMP shows the frame after while it throws a player (ghost bumpers take one back
					// and burst into pieces of their bubble)
					obj.frameID = 1;
					obj.curFrame = firstFrame + 1;
				}
			}
			// As measured in JJ2+, an animation without frames keeps the frame of the template, it's drawn blank (see FinishTicks())
			obj._synced.NativeAnim = std::int32_t(nativeAnim);
			obj._synced.CurAnim = obj.curAnim;
			obj._synced.CurFrame = obj.curFrame;
		}

		obj._synced.SkinOffsetY = GetSkinOffsetY(levelScripts, obj, actor);
		obj.yPos += obj._synced.SkinOffsetY;
		obj._synced.YPos = obj.yPos;
	}

	float ScriptObjectHost::GetSkinOffsetY(LevelScriptLoader* levelScripts, const jjOBJ& obj, const Actors::ActorBase& actor)
	{
		// JJ2 rests the frame of an object on the ground by its coldspot, the object of the game stands by its hitbox - a walker
		// a script gave an animation of its own (penguins) is placed so the coldspot is where the hitbox ends, or the
		// frame would float above the ground or sink into it, and putOnGround() of the script would push it through
		// By the first frame of the animation, the others often have no coldspot (as the converter takes it)
		if (auto* spring = runtime_cast<Actors::Environment::Spring>(&actor)) {
			// A spring on the floor is 9 px above it in JJ2+ (measured), the spring of the game rests a pixel higher
			return (spring->GetLegacyLaunchSpeed().Y < 0.0f ? 1.0f : 0.0f);
		}

		auto& tables = levelScripts->GetAnimationTables();
		std::uint32_t frameCount, firstFrame;
		if (obj._skinAnim <= 0 || !actor.GetState(Actors::ActorState::ApplyGravitation) || actor.GetState(Actors::ActorState::IsSolidObject) ||
			!tables.GetAnimationFrames(std::uint32_t(obj._skinAnim), frameCount, firstFrame) || frameCount == 0) {
			return 0.0f;
		}
		Recti frameRect; Vector2i coldSpot;
		if (!tables.GetFrameSpots(firstFrame, frameRect, coldSpot) || coldSpot == Vector2i::Zero) {
			return 0.0f;
		}
		// The coldspot is in the first masked row, as putOnGround() leaves it - a walker standing on the ground may end a pixel
		// or two above it by its hitbox (penguins floated)
		float groundY = actor.AABBInner.B;
		auto* tileMap = actor._levelHandler->TileMap();
		if (tileMap != nullptr && actor.GetState(Actors::ActorState::CanJump)) {
			Tiles::TileCollisionParams params = { Tiles::TileDestructType::None, true };
			float x = std::floor(actor._pos.X);
			float y = std::floor(groundY);
			for (std::int32_t i = 0; i < 4; i++) {
				if (!tileMap->IsTileEmpty(AABBf(x, y + float(i), x, y + float(i)), params)) {
					groundY = y + float(i);
					break;
				}
			}
		}
		return (groundY + PositionOffset - actor._pos.Y) - float(frameRect.Y - coldSpot.Y);
	}

	void ScriptObjectHost::PushToActor(jjOBJ& obj, Actors::ActorBase& actor, bool deferKill)
	{
		jjOBJ::SyncedState& synced = obj._synced;

		auto* vine = runtime_cast<Actors::Environment::SwingingVine>(&actor);
		if (vine != nullptr) {
			// A vine hangs from its origin, its end follows from the swing (see SetVineEnd())
			Vector2f origin(obj.xOrg + PositionOffset, obj.yOrg + PositionOffset);
			if (actor._pos != origin) {
				actor.MoveInstantly(origin, Actors::MoveType::Absolute | Actors::MoveType::Force);
			}
			std::int32_t length, position, speed;
			vine->GetSwing(length, position, speed);
			if (obj.get_var(1) != length || obj.get_var(2) != position || obj.get_var(3) != speed) {
				vine->SetSwing(obj.get_var(1), obj.get_var(2), obj.get_var(3));
			}
		} else if (obj.xPos != synced.XPos || obj.yPos != synced.YPos) {
			Vector2f pos(obj.xPos + PositionOffset, obj.yPos + PositionOffset - synced.SkinOffsetY);
			if (auto* collectible = runtime_cast<Actors::Collectibles::CollectibleBase>(&actor)) {
				if (collectible->_untouched) {
					// It floats around the new place
					float floatOffset = actor._pos.Y - collectible->_startingY;
					collectible->_startingY = pos.Y;
					pos.Y += floatOffset;
				}
			}
			actor.MoveInstantly(pos, Actors::MoveType::Absolute | Actors::MoveType::Force);
		}
		if (synced.PushSpeeds || obj.xSpeed != synced.XSpeed || obj.ySpeed != synced.YSpeed) {
			synced.PushSpeeds = false;
			if (auto* spring = runtime_cast<Actors::Environment::Spring>(&actor)) {
				// The speeds of a spring are what it launches by, it doesn't move
				spring->SetLegacyLaunchSpeed(Vector2f(obj.xSpeed, obj.ySpeed));
			} else if (auto* solid = runtime_cast<Actors::SolidObjectBase>(&actor); solid != nullptr &&
				(solid->Movable || runtime_cast<Actors::Solid::GenericContainer>(&actor) != nullptr)) {
				// A crate, a barrel or a box moves sideways only when pushed, the original sets its horizontal speed in every tick
				actor._speed.Y = obj.ySpeed;
			} else {
				actor._speed = Vector2f(obj.xSpeed, obj.ySpeed);
			}
		}
		if (auto* platform = runtime_cast<Actors::Solid::MovingPlatform>(&actor)) {
			// A platform swings from xOrg and yOrg, which a behavior may move, by `var[1]` (one may hang from another
			// that swings the other way)
			Vector2f origin(obj.xOrg + PositionOffset, obj.yOrg + PositionOffset);
			if (origin != platform->GetOriginPos()) {
				platform->SetOriginPos(origin);
			}
			if (obj.get_var(1) != platform->GetEventSpeed()) {
				platform->SetEventSpeed(obj.get_var(1));
			}
		} else if (auto* ambientSound = runtime_cast<Actors::Environment::AmbientSound>(&actor)) {
			std::int32_t volume = std::clamp<std::int32_t>(obj.get_var(1), 0, 255);
			if (volume != ambientSound->GetVolume()) {
				ambientSound->SetVolume(std::uint8_t(volume));
			}
		} else if (auto* giantGem = runtime_cast<Actors::Collectibles::GemGiant>(&actor)) {
			// A super gem breaks into gems of the color in `var[0]`, 1 red to 4 purple (a script makes them of other colors)
			std::int32_t color = obj.get_var(0);
			giantGem->SetGemColor(std::uint8_t(color >= 1 && color <= 4 ? color - 1 : 0));
		} else if (auto* bee = runtime_cast<Actors::Enemies::Bee>(&actor)) {
			// A bee circles xOrg and yOrg, a behavior may move them and keep it attacking by `counter` (totems)
			Vector2f origin(obj.xOrg + PositionOffset, obj.yOrg + PositionOffset);
			if (origin != bee->GetOriginPos()) {
				bee->SetOriginPos(origin);
			}
			if (obj.counter != bee->GetLegacyCounter()) {
				bee->SetAttackTicksLeft(obj.counter);
			}
		} else if (auto* rapier = runtime_cast<Actors::Enemies::Rapier>(&actor)) {
			// A rapier floats about xOrg and yOrg and flies back to them, a behavior may move them (ghosts send it at a player)
			Vector2f origin(obj.xOrg + PositionOffset, obj.yOrg + PositionOffset);
			if (origin != rapier->GetOriginPos()) {
				rapier->SetOriginPos(origin);
			}
		}
		if (obj.direction != synced.Direction && obj.direction != 0) {
			actor.SetFacingLeft(obj.direction < 0);
		}
		if (obj.energy != synced.Energy) {
			// No energy doesn't kill it, as measured in JJ2+, only the next hit does (a serpent counts down to the next
			// level with none)
			actor.SetHealth(std::max<std::int32_t>(obj.energy, 1));
		}
		if (obj.points != synced.Points) {
			if (auto* enemy = runtime_cast<Actors::Enemies::EnemyBase>(&actor)) {
				enemy->SetScoreValue(obj.points);
			}
		}
		if (auto* shot = runtime_cast<Actors::Weapons::ShotBase>(&actor)) {
			// A bullet hurts by its `animSpeed` and freezes by its `freeze`, as in JJ2+ (a laser on the slot of the Freezer)
			if (obj._scriptedBullet) {
				// One that freezes doesn't hurt what it freezes (measured in JJ2+)
				shot->SetStrength(obj.freeze > 0 ? 0 : std::max<std::int32_t>(obj.animSpeed, 1));
			}
			if (obj.freeze != synced.Freeze) {
				shot->SetFrozenDuration(float(obj.freeze) * 60.0f / 70.0f);
			}
		} else if (obj.freeze != synced.Freeze) {
			if (obj.freeze > 0) {
				actor._frozenTimeLeft = float(obj.freeze) * 60.0f / 70.0f;
				actor._renderer.AnimPaused = true;
			} else {
				actor.ThawOnNextUpdate();
				actor._renderer.AnimPaused = false;
			}
		}
		synced.Freeze = obj.freeze;
		bool killDeferred = false;
		if (obj.state != synced.State) {
			if (obj.state == sKILL) {
				if (deferKill) {
					killDeferred = true;
				} else if (actor._health > 0) {
					actor.DecreaseHealth(INT32_MAX);
				}
			} else if (obj.state == sDEACTIVATE) {
				DeactivateActor(actor);
			} else if (obj.state == sSTOP) {
				if (auto* dragonfly = runtime_cast<Actors::Enemies::Dragonfly>(&actor)) {
					// A script sends it home so (a dragonfly done eating a grub)
					dragonfly->ReturnHome();
				}
			} else if (auto* hatter = runtime_cast<Actors::Enemies::MadderHatter>(&actor)) {
				// A script makes it attack by STATE::FIRE and walk on by WALK, as BEHAVIOR::HATTER does
				if (obj.state == sFIRE) {
					hatter->StartAttack();
				} else if (obj.state == sWALK) {
					hatter->StopAttack();
				}
			} else if (auto* rapier = runtime_cast<Actors::Enemies::Rapier>(&actor)) {
				// A script makes it attack by STATE::FLY from the step in `var[5]` (ghosts keep it flying back), and float by FLOAT
				if (obj.state == sFLY && rapier->GetLegacyState() != sFLY) {
					rapier->StartFlying(obj.get_var(5));
				} else if (obj.state == sFLOAT && rapier->GetLegacyState() != sFLOAT) {
					rapier->StartFloating();
				}
			} else if (auto* checkpoint = runtime_cast<Actors::Environment::Checkpoint>(&actor)) {
				// A script makes a checkpoint usable again by STATE::SLEEP, and activates it for the player in `special` by ACTION
				if (obj.state == sSLEEP) {
					checkpoint->Reset();
				} else if (obj.state == sACTION && !checkpoint->IsActivated()) {
					Actors::Player* player = nullptr;
					if ((obj.special & cPLAYER) != 0 && obj._host != nullptr) {
						player = obj._host->_levelScripts->GetPlayerByScriptID(obj.special & 0x7FFF);
					}
					checkpoint->Activate(player);
				}
			}
		}

		synced.XPos = obj.xPos;
		synced.YPos = obj.yPos;
		synced.XSpeed = obj.xSpeed;
		synced.YSpeed = obj.ySpeed;
		synced.Direction = obj.direction;
		synced.Energy = obj.energy;
		if (!killDeferred) {
			// A kill the behavior lets be still kills it afterwards
			synced.State = obj.state;
		}
	}

	float ScriptObjectHost::GetRestingY(const Actors::ActorBase& actor)
	{
		// A pickup of the original floats only as it's drawn, the object stays where it is - scripts take the phase of
		// floating of their own from its position, which a floating collectible would turn into a jitter
		if (auto* collectible = runtime_cast<Actors::Collectibles::CollectibleBase>(&actor)) {
			if (collectible->_untouched) {
				return collectible->_startingY;
			}
		}
		return actor._pos.Y;
	}

	Vector2f ScriptObjectHost::GetSpawnPos(const Actors::ActorBase& actor)
	{
		return Vector2f(float(actor._spawnPos.X) - PositionOffset, float(actor._spawnPos.Y) - PositionOffset);
	}

	Vector2i ScriptObjectHost::GetOriginTile(const Actors::ActorBase& actor)
	{
		return actor._originTile;
	}

	void ScriptObjectHost::DeleteActor(Actors::ActorBase& actor)
	{
		// The event stays as it is, its object isn't spawned again - a generator makes another one, as it does in JJ2, once it
		// sees the object gone
		if (actor.GetState(Actors::ActorState::IsFromGenerator)) {
			actor._health = 0;
		}
		actor.SetState(Actors::ActorState::IsDestroyed, true);
	}

	void ScriptObjectHost::DeactivateActor(Actors::ActorBase& actor)
	{
		// The event spawns its object again when it's seen again, a generator at once (it would keep this one alive otherwise)
		if ((actor.GetState() & (Actors::ActorState::IsCreatedFromEventMap | Actors::ActorState::IsFromGenerator)) != Actors::ActorState::None) {
			if (auto* events = actor._levelHandler->EventMap()) {
				if (actor.GetState(Actors::ActorState::IsFromGenerator)) {
					events->ResetGenerator(actor._originTile.X, actor._originTile.Y);
				}
				events->Deactivate(actor._originTile.X, actor._originTile.Y);
			}
		}
		actor.SetState(Actors::ActorState::IsDestroyed, true);
	}

	bool ScriptObjectHost::IsOutOfActivationRange(LevelScriptLoader* levelScripts, const jjOBJ& obj)
	{
		// As measured in JJ2+, 30 tiles across or 25 up or down from every player; past its 800x600 the margin beyond the view stays
		constexpr float RangeX = 960.0f, RangeY = 800.0f;
		if (!obj._deactivates || obj.state == sDEACTIVATE || obj.state == sKILL) {
			return false;
		}
		Vector2i maxViewSize = levelScripts->GetLevelHandler()->GetMaxWorldViewSize();
		float rangeX = std::max(RangeX, maxViewSize.X * 0.5f + (RangeX - 400.0f));
		float rangeY = std::max(RangeY, maxViewSize.Y * 0.5f + (RangeY - 300.0f));
		bool anyPlayer = false;
		for (auto* player : levelScripts->GetLevelHandler()->GetPlayers()) {
			anyPlayer = true;
			Vector2f pos = player->GetPos();
			if (std::abs(obj.xPos - pos.X) <= rangeX && std::abs(obj.yPos - pos.Y) <= rangeY) {
				return false;
			}
		}
		return anyPlayer;
	}

	bool ScriptObjectHost::PrepareBehavior(asIScriptContext* ctx, asIScriptFunction* function)
	{
		std::int32_t r = ctx->Prepare(function);
		if (r < 0) {
			LOGW("Cannot prepare \"{}\" of a behavior (code {}), context state {}", function != nullptr ? function->GetDeclaration(true, true) : "null",
				r, std::int32_t(ctx->GetState()));
			return false;
		}
		return true;
	}

	bool ScriptObjectHost::CallScriptBehavior(LevelScriptLoader* levelScripts, jjOBJ& obj, const jjBEHAVIOR& behavior, bool draw)
	{
		if (behavior.function == nullptr && behavior.object == nullptr) {
			return false;
		}

		if (obj._startPending) {
			// Made as a pickup of the game, which the game shows as floating, but this behavior hasn't started it yet
			// (puppets made of pickups of the game)
			obj._startPending = false;
			if (obj.state == sFLOAT || obj.state == sFLOATFALL) {
				obj.state = sSTART;
				obj._synced.State = sSTART;
			}
		}

		LevelScriptLoader::EffectScope effectScope(levelScripts, &obj);
		// In JJ2+ every machine has the object, which does something to its own player only, so all players are local for it and
		// the nearest one is `jjLocalPlayers[0]`
		bool isServerOnly = levelScripts->IsReplicatingEffects();
		Actors::Player* nearestPlayer = (isServerOnly ? levelScripts->FindNearestPlayer(Vector2f(obj.xPos, obj.yPos)) : nullptr);
		LevelScriptLoader::StandInScope standIn(levelScripts, nearestPlayer != nullptr ? levelScripts->GetPlayerBackingStore(nearestPlayer) : nullptr, isServerOnly);
		Vector2f drawShift = GetCreatorDrawShift(levelScripts, obj);
		ScriptWorldCanvas* canvas = (drawShift != Vector2f::Zero ? &levelScripts->GetWorldCanvas() : levelScripts->_worldCanvas.get());
		Vector2f previousDrawShift = Vector2f::Zero;
		if (canvas != nullptr) {
			previousDrawShift = canvas->DrawShift;
			canvas->DrawShift = drawShift;
		}

		asIScriptEngine* engine = levelScripts->GetEngine();
		asIScriptContext* ctx = engine->RequestContext();
		bool watched = levelScripts->WatchLookContext(ctx);
		std::int32_t r = asSUCCESS;
		const jjOBJ::RunningBehavior runningBehavior = {
			(behavior.object != nullptr ? static_cast<const void*>(behavior.object) : static_cast<const void*>(behavior.function)),
			obj._runningBehavior
		};
		obj._runningBehavior = &runningBehavior;
		// The server doesn't have the objects a client made for its player, so it's told what they do to it
		bool reportsState = (obj._clientLocal && !obj._replica);
		if (reportsState) {
			levelScripts->BeginPlayerStateReport();
		}
		levelScripts->_objectBehaviorDepth++;
		if (behavior.object != nullptr) {
			// The object may lose its behavior while it runs, which would free the instance
			asIScriptObject* instance = behavior.object;
			instance->AddRef();
			const LevelScriptLoader::BehaviorMethods methods = levelScripts->GetBehaviorMethods(instance->GetObjectType());
			if (methods.OnBehave != nullptr && PrepareBehavior(ctx, methods.OnBehave)) {
				ctx->SetObject(instance);
				ctx->SetArgObject(0, &obj);
				r = ctx->Execute();
			}
			// What relates to drawing the object, called every time the behavior is unless it's told not to draw
			if (draw && r != asEXECUTION_EXCEPTION) {
				if (asIScriptFunction* onDraw = methods.OnDraw) {
					if (PrepareBehavior(ctx, onDraw)) {
						ctx->SetObject(instance);
						ctx->SetArgObject(0, &obj);
						r = ctx->Execute();
					}
				}
			}
			instance->Release();
		} else if (PrepareBehavior(ctx, behavior.function)) {
			ctx->SetArgObject(0, &obj);
			r = ctx->Execute();
		}
		obj._runningBehavior = runningBehavior.Outer;
		levelScripts->_objectBehaviorDepth--;
		if (reportsState) {
			levelScripts->EndPlayerStateReport();
		}
		if (canvas != nullptr) {
			canvas->DrawShift = previousDrawShift;
		}
		if (r == asEXECUTION_EXCEPTION) {
			ScriptLoader::LogException(ctx);
		}
		if (watched) {
			ctx->ClearLineCallback();
		}
		engine->ReturnContext(ctx);
		return true;
	}

	bool ScriptObjectHost::CallIsSolid(LevelScriptLoader* levelScripts, jjOBJ& obj)
	{
		// `onIsSolid()` of the class of the behavior decides, an object without one is solid
		asIScriptObject* instance = obj.behavior.object;
		if (instance == nullptr) {
			return true;
		}
		asIScriptFunction* onIsSolid = levelScripts->GetBehaviorMethods(instance->GetObjectType()).OnIsSolid;
		if (onIsSolid == nullptr) {
			return true;
		}
		asIScriptEngine* engine = levelScripts->GetEngine();
		asIScriptContext* ctx = engine->RequestContext();
		bool solid = true;
		instance->AddRef();
		if (PrepareBehavior(ctx, onIsSolid)) {
			ctx->SetObject(instance);
			ctx->SetArgObject(0, &obj);
			std::int32_t r = ctx->Execute();
			if (r == asEXECUTION_FINISHED) {
				solid = (ctx->GetReturnByte() != 0);
			} else if (r == asEXECUTION_EXCEPTION) {
				ScriptLoader::LogException(ctx);
			}
		}
		instance->Release();
		engine->ReturnContext(ctx);
		return solid;
	}

	bool ScriptObjectHost::CallObjectHit(LevelScriptLoader* levelScripts, jjOBJ& obj, jjOBJ* bullet, jjPLAYER* player, std::int32_t force)
	{
		// The server stands in for the machine of the player, which has the object in JJ2+ (a ring of fire throws only a local player)
		LevelScriptLoader::StandInScope standIn(levelScripts, player);

		// As for the behavior of an object only a client has, see CallScriptBehavior()
		struct ReportScope {
			LevelScriptLoader* LevelScripts;
			~ReportScope() {
				if (LevelScripts != nullptr) {
					LevelScripts->EndPlayerStateReport();
				}
			}
		};
		ReportScope reportScope = { obj._clientLocal && !obj._replica ? levelScripts : nullptr };
		if (reportScope.LevelScripts != nullptr) {
			levelScripts->BeginPlayerStateReport();
		}

		LevelScriptLoader::EffectScope effectScope(levelScripts, &obj);
		asIScriptEngine* engine = levelScripts->GetEngine();
		asIScriptContext* ctx = engine->RequestContext();

		// The method of the behavior, if it has one, decides first
		if (asIScriptObject* instance = obj.behavior.object) {
			instance->AddRef();
			asIScriptFunction* onObjectHit = levelScripts->GetBehaviorMethods(instance->GetObjectType()).OnObjectHit;
			if (onObjectHit != nullptr && PrepareBehavior(ctx, onObjectHit)) {
				ctx->SetObject(instance);
				ctx->SetArgObject(0, &obj);
				ctx->SetArgObject(1, bullet);
				ctx->SetArgObject(2, player);
				ctx->SetArgDWord(3, std::uint32_t(force));
				std::int32_t r = ctx->Execute();
				bool handled = (r == asEXECUTION_FINISHED && ctx->GetReturnByte() != 0);
				if (r == asEXECUTION_EXCEPTION) {
					ScriptLoader::LogException(ctx);
				}
				if (handled) {
					instance->Release();
					engine->ReturnContext(ctx);
					return true;
				}
			}
			instance->Release();
		}

		// Then the global ones, kept by JJ2+ for older scripts
		bool called = false;
		for (std::int32_t i = 0; i < levelScripts->GetModuleCount(); i++) {
			asIScriptFunction* globalObjectHit = levelScripts->GetGlobalObjectHit(i);
			if (globalObjectHit == nullptr || !PrepareBehavior(ctx, globalObjectHit)) {
				continue;
			}
			ctx->SetArgObject(0, &obj);
			ctx->SetArgObject(1, bullet);
			ctx->SetArgObject(2, player);
			ctx->SetArgDWord(3, std::uint32_t(force));
			if (ctx->Execute() == asEXECUTION_EXCEPTION) {
				ScriptLoader::LogException(ctx);
			}
			called = true;
		}
		engine->ReturnContext(ctx);
		return called;
	}

	void jjOBJ::CopyTemplate(const jjOBJ& preset)
	{
		xOrg = preset.xOrg;
		yOrg = preset.yOrg;
		xPos = preset.xPos;
		yPos = preset.yPos;
		xSpeed = preset.xSpeed;
		ySpeed = preset.ySpeed;
		xAcc = preset.xAcc;
		yAcc = preset.yAcc;
		counter = preset.counter;
		curFrame = preset.curFrame;
		age = preset.age;
		curAnim = preset.curAnim;
		killAnim = preset.killAnim;
		freeze = preset.freeze;
		lightType = preset.lightType;
		frameID = preset.frameID;
		noHit = preset.noHit;
		energy = preset.energy;
		light = preset.light;
		objType = preset.objType;
		state = preset.state;
		points = preset.points;
		eventID = preset.eventID;
		direction = preset.direction;
		justHit = preset.justHit;
		oldState = preset.oldState;
		animSpeed = preset.animSpeed;
		special = preset.special;
		doesHurt = preset.doesHurt;
		counterEnd = preset.counterEnd;
		behavior = preset.behavior;

		std::memcpy(_vars, preset._vars, sizeof(_vars));
		creator = preset.creator;
		_bulletHandling = preset._bulletHandling;
		_playerHandling = preset._playerHandling;
		_ricochetProp = preset._ricochetProp;
		_freezable = preset._freezable;
		_blastable = preset._blastable;
		_isTarget = preset._isTarget;
		_isTargetSet = preset._isTargetSet;
		_isTarget = preset._isTarget;
		_triggersTNT = preset._triggersTNT;
		_deactivates = preset._deactivates;
		_scriptedCollisions = preset._scriptedCollisions;
		_bulletHandlingSet = preset._bulletHandlingSet;
		_playerHandlingSet = preset._playerHandlingSet;

		// An animation a script gave the template is the one the object shows (not the one of the template, see
		// LevelScriptLoader::GetObjectPreset())
		_skinAnim = (preset.curAnim > 0 && preset.curAnim != preset._synced.CurAnim ? preset.curAnim : 0);
		_ownFrame = (_skinAnim == 0 && preset.curFrame != 0 && preset.curFrame != preset._synced.CurFrame);
		_synced.LightType = preset._synced.LightType;
		_synced.Light = preset._synced.Light;
	}
}

namespace Jazz2::Scripting
{
	void LevelScriptLoader::OnActorAdded(const std::shared_ptr<Actors::ActorBase>& actor)
	{
		_lastObjectId = 0;
		if (actor.get() == _swappingActor) {
			// It takes the object ID of the one it replaces, see ProcessActorSwaps()
			return;
		}

		if (IsBossAreaActivated() && runtime_cast<Actors::Bosses::BossBase>(actor) != nullptr) {
			// A boss of JJ2 starts once a player has the boss active, also one that comes into view after the script activated
			// the boss (it isn't in the level yet here, see OnLevelUpdate())
			_pendingBossActivation = true;
		}

		// The bullets of the players are the objects of the events of their weapons, the powered-up ones 8 further, as in
		// JJ2+ - the players and effects are no objects of events
		std::uint8_t eventId;
		std::int32_t creatorId = -1;
		bool madeByObject = false;
		if (auto* shot = runtime_cast<Actors::Weapons::ShotBase>(actor.get())) {
			// There's no bullet of TNT but TNT itself, the ones of the 8th and the 9th weapon follow the 6th, there's none of a weapon JJ2+ doesn't have
			WeaponType weapon = shot->GetWeaponType();
			std::uint8_t bullet;
			bool shieldShot = true;
			// The bullets of the shields are objects of their own, whatever weapon they replace (FIRESHIELDBULLET...)
			if (runtime_cast<Actors::Weapons::ShieldFireShot>(shot) != nullptr) {
				bullet = Legacy::aPLAYERBULLETC1;
			} else if (runtime_cast<Actors::Weapons::ShieldWaterShot>(shot) != nullptr) {
				bullet = Legacy::aPLAYERBULLETC2;
			} else if (runtime_cast<Actors::Weapons::ShieldLightningShot>(shot) != nullptr) {
				bullet = Legacy::aPLAYERBULLETC3;
			} else if (runtime_cast<Actors::Weapons::ShieldLaserShot>(shot) != nullptr) {
				bullet = Legacy::aPLAYERLASER;
			} else {
				shieldShot = false;
			}
			if (shieldShot) {
				// See below
			} else if (weapon >= WeaponType::Blaster && weapon <= WeaponType::Toaster) {
				bullet = std::uint8_t(Legacy::aPLAYERBULLET1 + std::uint8_t(weapon));
			} else if (weapon == WeaponType::Pepper) {
				bullet = Legacy::aPLAYERBULLET8;
			} else if (weapon == WeaponType::Electro) {
				bullet = Legacy::aPLAYERBULLET9;
			} else if (weapon == WeaponType::TNT && actor.get() == _firingBullet.Shot) {
				// TNT flying as a bullet (see IsScriptedWeapon()), it has no powered-up object
				bullet = Legacy::aTNT;
			} else {
				return;
			}
			bool hasPoweredUp = (!shieldShot && bullet != Legacy::aTNT);
			eventId = std::uint8_t(bullet + (hasPoweredUp && shot->IsUpgraded() ? Legacy::aPLAYERBULLETP1 - Legacy::aPLAYERBULLET1 : 0));
			if (actor.get() == _firingBullet.Shot) {
				// Also a player of another machine, which is no player here (see FireScriptedBullets())
				creatorId = _firingBullet.OwnerID;
			} else if (Actors::Player* owner = shot->GetOwner()) {
				creatorId = GetScriptPlayerID(owner);
			}
		} else if (auto* placedTnt = runtime_cast<Actors::Weapons::TNT>(actor.get())) {
			eventId = Legacy::aTNT;
			if (Actors::Player* owner = placedTnt->GetOwner()) {
				creatorId = GetScriptPlayerID(owner);
			}
		} else if (runtime_cast<Actors::Environment::AirboardGenerator>(actor.get()) != nullptr) {
			// The generator of the original makes an airboard the player takes, here the generator is the airboard
			eventId = Legacy::aAIRBOARD;
		} else if (Legacy::FindEnemyProjectile(*actor) != nullptr) {
			// The scripts of JJ2+ find them to replace them (see EnsureObjectView())
			eventId = Legacy::aBULLET;
			madeByObject = true;
		} else if (Actors::Bosses::Uterus::GetShieldPartOwner(actor.get()) != nullptr) {
			// The shield of a uterus is made of its spike balls in JJ2+, scripts give them their energy
			eventId = Legacy::aUTERUSEL;
			madeByObject = true;
		} else {
			EventType type = actor->GetSpawnEventType();
			if (type == EventType::Empty) {
				return;
			}
			eventId = std::uint8_t(GetEventTranslator().ToOriginal(type, actor->GetSpawnEventParams()) & 0xFF);
		}

		std::int32_t objectId = RegisterObject(actor, nullptr, eventId);
		_lastObjectId = objectId;
		if (objectId <= 0) {
			return;
		}
		// What an object makes in its update is made by it as JJ2+ tells it (the spit of a hatter, the crab of a uterus)
		Actors::ActorBase* maker = Actors::Bosses::Uterus::GetShieldPartOwner(actor.get());
		bool fromEventMap = ((actor->GetState() & (Actors::ActorState::IsCreatedFromEventMap | Actors::ActorState::IsFromGenerator)) != Actors::ActorState::None);
		if (maker == nullptr && !fromEventMap) {
			maker = Actors::ActorBase::GetUpdatingActor();
			if (maker == actor.get() || runtime_cast<Actors::Player>(maker) != nullptr) {
				maker = nullptr;
			}
		}
		auto makerIt = (maker != nullptr ? _objectIdsByActor.find(maker) : _objectIdsByActor.end());
		if (creatorId >= 0) {
			_objectSlots[objectId].CreatorType = Legacy::cPLAYER;
			_objectSlots[objectId].CreatorID = std::uint16_t(creatorId);
		} else if (!fromEventMap && runtime_cast<Actors::Collectibles::CollectibleBase>(actor.get()) != nullptr) {
			// What an enemy drops or a crate gives is made by the player in JJ2 (scripts tell a drop by it)
			_objectSlots[objectId].CreatorType = Legacy::cPLAYER;
			_objectSlots[objectId].CreatorID = 0;
		} else if (madeByObject || makerIt != _objectIdsByActor.end()) {
			_objectSlots[objectId].CreatorType = Legacy::cOBJECT;
			if (makerIt != _objectIdsByActor.end()) {
				_objectSlots[objectId].CreatorID = std::uint16_t(makerIt->second);
			}
		}

		// A template no script asked for is as the game has it
		Legacy::jjOBJ* preset = _objectPresets[eventId];
		if (preset == nullptr) {
			return;
		}

		// The energy a script gave the template, also what a hosted object starts with (a clown hurt below 100) - a boss
		// starts its fight with it
		if (preset->energy != preset->_synced.Energy) {
			actor->SetHealth(std::max<std::int32_t>(preset->energy, 1));
			if (auto* boss = runtime_cast<Actors::Bosses::BossBase>(actor.get())) {
				boss->SetBaseHealth(std::max<std::int32_t>(preset->energy, 1));
			}
		}
		if (preset->points != preset->_synced.Points) {
			if (auto* enemy = runtime_cast<Actors::Enemies::EnemyBase>(actor.get())) {
				enemy->SetScoreValue(preset->points);
			}
		}
		// An animation a script gave the template is what the objects show (see jjOBJ::CopyTemplate())
		if (Legacy::ScriptObjectHost::NeedsHost(*preset) || (preset->curAnim > 0 && preset->curAnim != preset->_synced.CurAnim)) {
			if (Legacy::jjOBJ* obj = EnsureObjectView(objectId)) {
				HostObject(obj, actor.get());
				auto* tnt = runtime_cast<Actors::Weapons::TNT>(actor.get());
				if (Actors::Player* owner = (tnt != nullptr ? tnt->GetOwner() : nullptr)) {
					// The scripts find it exactly where the player is
					obj->xPos = obj->xOrg = owner->GetPos().X;
					obj->yPos = obj->yOrg = owner->GetPos().Y + Legacy::jjPLAYER::PlayerOffsetY;
				}
			}
		}
		if (runtime_cast<Actors::Bosses::Uterus>(maker) != nullptr && runtime_cast<Actors::Enemies::Crab>(actor.get()) != nullptr) {
			// A uterus drops its crab in STATE::FALL, as JJ2+ has it (a behavior of a script of the template runs it so)
			if (Legacy::jjOBJ* obj = EnsureObjectView(objectId)) {
				obj->state = Legacy::sFALL;
			}
		}
		// TNT whose template a script gave another kill animation blows up into that one, as the original makes its explosion
		if (auto* tnt = runtime_cast<Actors::Weapons::TNT>(actor.get())) {
			const Legacy::PresetAnimation* presetAnim = Legacy::FindPresetAnimation(eventId);
			std::int32_t killSetID = (presetAnim != nullptr ? Legacy::AnimationTables::GetSetID(presetAnim->KillSet, versionTSF) : -1);
			std::uint32_t killFirstAnim = (killSetID >= 0 ? GetAnimationTables().GetFirstAnim(killSetID) : 0);
			std::int16_t defaultKillAnim = std::int16_t(killFirstAnim != 0 ? killFirstAnim + presetAnim->KillAnimation : 0);
			std::int16_t killAnim = preset->killAnim;
			if (killAnim > 0 && killAnim != defaultKillAnim) {
				tnt->SetExplosionOverride([this, killAnim](Vector2f pos) {
					AddExplosion(pos.X, pos.Y, killAnim);
				});
			}
		}
		// A template turned upside down turns its objects (bird cages hanging from the ceiling)
		if (Legacy::ScriptObjectHost::IsUpsideDown(preset->direction)) {
			Legacy::ScriptObjectHost::TurnUpsideDown(*actor);
		}
	}

	std::shared_ptr<Actors::ActorBase> LevelScriptLoader::SpawnSceneryObject(const Actors::ActorActivationDetails& details)
	{
		// Every scenery event in view gets here once (see Events::EventMap::SpawnTileEvent()), most of them don't need an
		// object - the one of the tile that does is driven by the script as the other objects of events are (see OnActorAdded())
		auto* levelHandler = runtime_cast<LevelHandler>(details.LevelHandler);
		LevelScriptLoader* _this = (levelHandler != nullptr ? levelHandler->_scripts.get() : nullptr);
		if (_this == nullptr) {
			return nullptr;
		}
		std::uint8_t eventId = std::uint8_t(_this->GetEventTranslator().ToOriginal(details.Type, details.Params) & 0xFF);
		Legacy::jjOBJ* preset = _this->_objectPresets[eventId];
		// Trigger scenery stops switching its tile by itself once it has an object, it gets one only where a behavior drives it
		bool lookedUp = (_this->_scriptUsesScenery && details.Type != EventType::TriggerArea);
		if (preset == nullptr || (!lookedUp && !Legacy::ScriptObjectHost::NeedsHost(*preset))) {
			return nullptr;
		}

		std::shared_ptr<Actors::ActorBase> actor = std::make_shared<Legacy::ScriptSceneryObject>();
		actor->OnActivated(details);
		if (details.Type == EventType::TriggerArea) {
			// Its behavior switches the tile, it isn't switched by the trigger by itself any more (gates of two
			// locks open by both triggers), see RunTriggerScenery()
			if (auto* tileMap = levelHandler->TileMap()) {
				tileMap->ClearTileTrigger(details.Pos.X / Tiles::TileSet::DefaultTileSize, details.Pos.Y / Tiles::TileSet::DefaultTileSize);
			}
		}
		return actor;
	}

	void LevelScriptLoader::CreateTeamBases()
	{
#if defined(WITH_MULTIPLAYER)
		// The bases are no objects of the event map here (see MpLevelHandler::BuildCtfBases()), but scripts look for them,
		// move them or make something else of them
		auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler);
		if (mpHandler == nullptr || !Multiplayer::UsesCtfFlags(mpHandler->GetGameMode())) {
			return;
		}

		SmallVector<Pair<Vector2f, std::uint16_t>, 0> bases;
		mpHandler->FindEventPositions(EventType::CtfBase, bases);
		for (const auto& base : bases) {
			std::uint8_t params[Events::EventSpawner::SpawnParamsSize] = {};
			params[0] = std::uint8_t(base.second() & 0xFF);
			if (params[0] >= arraySize(_teamBases) || _teamBases[params[0]].ObjectId != 0) {
				continue;
			}

			Actors::ActorActivationDetails details(_levelHandler, Vector3i(std::int32_t(base.first().X), std::int32_t(base.first().Y), ILevelHandler::MainPlaneZ), params);
			details.Type = EventType::CtfBase;
			details.State = Actors::ActorState::PreserveOnRollback;
			std::shared_ptr<Actors::ActorBase> actor = std::make_shared<Legacy::ScriptEventObject>();
			actor->OnActivated(details);
			_addingTeamBase = true;
			_levelHandler->AddActor(actor);
			_addingTeamBase = false;

			TeamBase& teamBase = _teamBases[params[0]];
			teamBase.Actor = actor;
			teamBase.Pos = base.first();
			teamBase.ObjectId = _lastObjectId;
		}
#endif
	}

	bool LevelScriptLoader::GetTeamBase(std::uint8_t team, bool isFlagTaken, Vector2f& offset, bool& isHidden)
	{
		offset = Vector2f::Zero;
		isHidden = false;
		if (team >= arraySize(_teamBases) || _teamBases[team].ObjectId <= 0) {
			return false;
		}
		auto actor = _teamBases[team].Actor.lock();
		if (actor == nullptr || actor->GetState(Actors::ActorState::IsDestroyed)) {
			isHidden = true;
			return true;
		}
		auto it = _objectIdsByActor.find(actor.get());
		Legacy::jjOBJ* obj = (it != _objectIdsByActor.end() ? _objectSlots[it->second].Object : nullptr);
		if (obj != nullptr) {
			offset = Vector2f(obj->xOrg, obj->yOrg) - _teamBases[team].Pos;
			isHidden = (obj->behavior.function != nullptr || obj->behavior.object != nullptr || obj->behavior.behaviorId == Legacy::aUNKNOWN);
			if (isHidden && GetGameTick() - _teamBases[team].LastBehaviorTick <= 2) {
				// The behavior of the game tells by it whether the flag is there
				obj->set_var(0, isFlagTaken ? 1 : 0);
			}
		}
		return true;
	}

	bool LevelScriptLoader::IsTeamBaseReplaced(std::uint8_t team) const
	{
		constexpr std::int32_t MaxTicksWithoutBehavior = 70;
		return (team < arraySize(_teamBases) && GetGameTick() - _teamBases[team].LastBehaviorTick > MaxTicksWithoutBehavior);
	}

	std::shared_ptr<Actors::ActorBase> LevelScriptLoader::SpawnPassthroughObject(const Actors::ActorActivationDetails& details)
	{
		// An event the game has nothing of gets an object only where a script drives it, as SpawnSceneryObject() does
		auto* levelHandler = runtime_cast<LevelHandler>(details.LevelHandler);
		LevelScriptLoader* _this = (levelHandler != nullptr ? levelHandler->_scripts.get() : nullptr);
		if (_this == nullptr) {
			return nullptr;
		}
		std::uint8_t eventId = std::uint8_t(_this->GetEventTranslator().ToOriginal(details.Type, details.Params) & 0xFF);
		Legacy::jjOBJ* preset = _this->_objectPresets[eventId];
		if (preset == nullptr || !Legacy::ScriptObjectHost::NeedsHost(*preset)) {
			return nullptr;
		}

		std::shared_ptr<Actors::ActorBase> actor = std::make_shared<Legacy::ScriptEventObject>();
		actor->OnActivated(details);
		return actor;
	}

	namespace
	{
		// The events of scenery of JJ2+, a bit each in LevelScriptLoader::_sceneryObjectsMask
		constexpr std::uint8_t SceneryEvents[] = { Legacy::aDESTRUCTSCENERY, Legacy::aDESTRUCTSCENERYBOMB, Legacy::aCOLLAPSESCENERY, Legacy::aSTOMPSCENERY,
			Legacy::aTRIGGERSCENERY };
	}

	std::uint8_t LevelScriptLoader::GetSceneryObjectsMask() const
	{
		std::uint8_t mask = 0;
		for (std::size_t i = 0; i < arraySize(SceneryEvents); i++) {
			Legacy::jjOBJ* preset = _objectPresets[SceneryEvents[i]];
			bool lookedUp = (_scriptUsesScenery && SceneryEvents[i] != Legacy::aTRIGGERSCENERY);
			if (preset != nullptr && (lookedUp || Legacy::ScriptObjectHost::NeedsHost(*preset))) {
				mask |= std::uint8_t(1 << i);
			}
		}
		return mask;
	}

	void LevelScriptLoader::RefreshSceneryObjects()
	{
		// A template that came to need an object after the scenery in view was activated (in onLevelBegin(), when it already
		// is) - that scenery is activated again, which makes the objects. It costs nothing while the templates stay as they are.
		// A bit is never cleared, the objects made stay, so the scenery is never activated again where it has one.
		std::uint8_t mask = GetSceneryObjectsMask();
		std::uint8_t added = std::uint8_t(mask & ~_sceneryObjectsMask);
		_sceneryObjectsMask |= mask;
		Events::EventMap* events = _levelHandler->EventMap();
		if (added == 0 || events == nullptr) {
			return;
		}

		events->ForEachEvent([this, added](Events::EventMap::EventTile& tile, std::int32_t x, std::int32_t y) {
			if (tile.IsEventActive && (tile.Event == EventType::SceneryDestruct || tile.Event == EventType::SceneryDestructButtstomp ||
				tile.Event == EventType::SceneryDestructSpeed || tile.Event == EventType::SceneryCollapse || tile.Event == EventType::TriggerArea)) {
				std::uint8_t eventId = std::uint8_t(GetEventTranslator().ToOriginal(tile.Event, tile.EventParams) & 0xFF);
				for (std::size_t i = 0; i < arraySize(SceneryEvents); i++) {
					if (SceneryEvents[i] == eventId && (added & (1 << i)) != 0) {
						tile.IsEventActive = false;
						break;
					}
				}
			}
			return true;
		});
	}

	LevelScriptLoader::BehaviorMethods LevelScriptLoader::GetBehaviorMethods(asITypeInfo* type)
	{
		auto it = _behaviorMethods.find(type);
		if (it == _behaviorMethods.end()) {
			BehaviorMethods methods;
			methods.OnBehave = type->GetMethodByDecl("void onBehave(jjOBJ@ obj)");
			methods.OnDraw = type->GetMethodByDecl("void onDraw(jjOBJ@ obj)");
			methods.OnObjectHit = type->GetMethodByDecl("bool onObjectHit(jjOBJ@, jjOBJ@, jjPLAYER@, int)");
			methods.OnIsSolid = type->GetMethodByDecl("bool onIsSolid(jjOBJ@)");
			it = _behaviorMethods.emplace(type, methods).first;
		}
		return it->second;
	}

	Legacy::jjOBJ* LevelScriptLoader::FindObjectPreset(std::uint8_t eventId) const
	{
		return _objectPresets[eventId];
	}

	bool LevelScriptLoader::GetStartingLook(std::uint8_t eventId, std::int32_t tileX, std::int32_t tileY, StartingLook& look)
	{
		Legacy::jjOBJ* preset = _objectPresets[eventId];
		if (preset == nullptr) {
			return false;
		}
		look.CurAnim = preset->curAnim;
		look.CurFrame = preset->curFrame;
		look.DrawnFrame = 0;
		look.Steady = false;
		if (preset->behavior.function == nullptr && preset->behavior.object == nullptr) {
			return true;
		}

		// A copy of the template in no level, whatever its behavior does to it or with it goes away with it
		void* mem = asAllocMem(sizeof(Legacy::jjOBJ));
		Legacy::jjOBJ* obj = new(mem) Legacy::jjOBJ();
		obj->CopyTemplate(*preset);
		obj->state = Legacy::sSTART;
		obj->xOrg = obj->xPos = float(tileX * 32 + 15);
		obj->yOrg = obj->yPos = float(tileY * 32 + 15);
		Legacy::jjBEHAVIOR behavior = obj->behavior;
		_lookObject = obj;
		_lookDrawnFrame = 0;
		_lookGameBehavior = false;
		_lookLines = 0;
		std::int32_t scriptTick = _scriptTick;
		// With onDraw(), some scripts choose the animation only there
		Legacy::ScriptObjectHost::CallScriptBehavior(this, *obj, behavior, true);
		look.CurAnim = obj->curAnim;
		look.CurFrame = obj->curFrame;
		look.DrawnFrame = _lookDrawnFrame;

		// A behavior of the game would animate an object of the game, the copy has none, so only one of the script is
		// watched for a while (a bomb that turns only to a player) - with the time going on
		constexpr std::int32_t SteadyTicks = 32;
		std::uint32_t shown = (look.DrawnFrame != 0 ? look.DrawnFrame : look.CurFrame);
		look.Steady = !_lookGameBehavior;
		for (std::int32_t i = 0; i < SteadyTicks && look.Steady; i++) {
			// A template that made itself a spring of the game (custom springs of MLLE) stands still as the spring does
			if (obj->behavior.function == nullptr && obj->behavior.object == nullptr && IsStillUntilUsed(obj->behavior.behaviorId)) {
				break;
			}
			_scriptTick++;
			_lookDrawnFrame = 0;
			behavior = obj->behavior;
			look.Steady = (Legacy::ScriptObjectHost::CallScriptBehavior(this, *obj, behavior, true) && !_lookGameBehavior &&
				(_lookDrawnFrame != 0 ? _lookDrawnFrame : obj->curFrame) == shown);
		}
		_scriptTick = scriptTick;
		_lookObject = nullptr;
		obj->Release();
		if (_lookLines > MaxLookLines) {
			LOGW("The behavior of the template of event {} was stopped, it ran too long", eventId);
			return false;
		}
		return true;
	}

	bool LevelScriptLoader::WatchLookContext(asIScriptContext* ctx)
	{
		// A behavior run only for its look may wait for what never happens there, it's stopped after so many lines
		if (_lookObject == nullptr) {
			return false;
		}
		ctx->SetLineCallback(asMETHOD(LevelScriptLoader, OnLookLine), this, asCALL_THISCALL);
		return true;
	}

	void LevelScriptLoader::OnLookLine(asIScriptContext* ctx)
	{
		if (++_lookLines > MaxLookLines) {
			ctx->Abort();
		}
	}

	bool LevelScriptLoader::IsStillUntilUsed(std::uint32_t behavior)
	{
		// BEHAVIOR::SPRING, AMMO15 and CRATE, whose objects stand still until a player uses them
		constexpr std::uint32_t BehaviorSpring = Legacy::aCOUNT + 6, BehaviorAmmo15 = Legacy::aCOUNT + 7, BehaviorCrate = Legacy::aCOUNT + 9;
		return (behavior == BehaviorSpring || behavior == BehaviorAmmo15 || behavior == BehaviorCrate);
	}

	void LevelScriptLoader::OnGameBehavior(const Legacy::jjOBJ& obj, std::uint32_t behavior)
	{
		if (&obj == _lookObject && !IsStillUntilUsed(behavior)) {
			_lookGameBehavior = true;
		}
		constexpr std::uint32_t BehaviorFlag = Legacy::aCOUNT + 12;
		if (behavior == Legacy::aFLAG || behavior == BehaviorFlag) {
			for (TeamBase& teamBase : _teamBases) {
				if (teamBase.ObjectId == obj.objectID) {
					teamBase.LastBehaviorTick = GetGameTick();
				}
			}
		}
	}

	void LevelScriptLoader::OnFrameDrawn(float x, float y, std::uint32_t frame, std::uint32_t mode)
	{
		// Its current frame if it's drawn where the object is (with parts over it), otherwise the last
		// frame drawn there - not its shadow or what it draws around itself
		if (_lookObject != nullptr && mode != Legacy::spriteType_SHADOW && std::abs(x - _lookObject->xPos) < 1.0f &&
			std::abs(y - _lookObject->yPos) < 1.0f && _lookDrawnFrame != _lookObject->curFrame) {
			_lookDrawnFrame = frame;
		}
	}

	std::uint32_t LevelScriptLoader::GetDefaultPresetAnimation(std::uint8_t eventId)
	{
		const Legacy::PresetAnimation* presetAnim = Legacy::FindPresetAnimation(eventId);
		if (presetAnim == nullptr) {
			return 0;
		}
		std::int32_t setID = Legacy::AnimationTables::GetSetID(presetAnim->Set, versionTSF);
		std::uint32_t firstAnim = (setID >= 0 ? GetAnimationTables().GetFirstAnim(setID) : 0);
		return (firstAnim != 0 ? firstAnim + presetAnim->Animation : 0);
	}

	void LevelScriptLoader::OnWeaponSprite(std::uint32_t slot, bool powered, std::uint32_t firstFrame, std::uint32_t frameCount)
	{
		if (slot >= 1 && slot <= 9) {
			_weaponSprites[slot - 1][powered ? 1 : 0][0] = firstFrame;
			// All of them are gone through whenever the icon is drawn, no animation has nearly so many
			_weaponSprites[slot - 1][powered ? 1 : 0][1] = std::min<std::uint32_t>(frameCount, 256);
		}
	}

	bool LevelScriptLoader::GetWeaponSprite(std::uint32_t slot, bool powered, std::uint32_t& firstFrame, std::uint32_t& frameCount) const
	{
		if (slot < 1 || slot > 9) {
			return false;
		}
		firstFrame = _weaponSprites[slot - 1][powered ? 1 : 0][0];
		frameCount = _weaponSprites[slot - 1][powered ? 1 : 0][1];
		return (firstFrame != 0 && frameCount > 0);
	}

	bool LevelScriptLoader::OnGameDrawsWeaponHud(Legacy::jjPLAYER* scriptPlayer)
	{
		// Only in the hook of the ammo, and only for a weapon the hook knows the sprite of, which is its icon then
		Actors::Player* player = (scriptPlayer != nullptr ? scriptPlayer->_player : nullptr);
		if (!_drawingHud || player == nullptr || player->GetCurrentWeapon() >= WeaponType::Count) {
			return false;
		}
		std::uint32_t slot = std::uint32_t(player->GetCurrentWeapon()) + 1;
		bool powered = ((player->GetWeaponUpgrades()[slot - 1] & 0x01) != 0);
		std::uint32_t firstFrame, frameCount;
		if (!GetWeaponSprite(slot, powered, firstFrame, frameCount)) {
			return false;
		}
		_gameDrawsWeaponHud = true;
		return true;
	}

	bool LevelScriptLoader::IsEventTemplateInactive(EventType type, const std::uint8_t* params)
	{
		if (type == EventType::Empty || type == EventType::PassthroughEvent) {
			return false;
		}
		// The events below are areas, not objects (only a template a script gave BEHAVIOR::INACTIVE counts)
		std::uint8_t eventId = std::uint8_t(GetEventTranslator().ToOriginal(type, params) & 0xFF);
		const Legacy::jjOBJ* preset = (eventId >= 32 ? _objectPresets[eventId] : nullptr);
		return (preset != nullptr && preset->behavior.function == nullptr && preset->behavior.object == nullptr &&
			preset->behavior.behaviorId == Legacy::aUNKNOWN);
	}

	Legacy::jjOBJ* LevelScriptLoader::GetObjectPreset(std::uint8_t eventId)
	{
		Legacy::jjOBJ*& preset = _objectPresets[eventId];
		if (preset == nullptr) {
			void* mem = asAllocMem(sizeof(Legacy::jjOBJ));
			preset = new(mem) Legacy::jjOBJ();
			preset->eventID = eventId;
			preset->behavior = Legacy::DefaultBehavior;
			preset->behavior.defaultId = eventId;
			preset->state = Legacy::sSTART;
			// Not as set by a script, it doesn't change how the objects are handled
			preset->_playerHandling = Legacy::GetDefaultPlayerHandling(eventId);
			// The animations of the objects in JJ2+, scripts take the frames of them to change them
			if (const Legacy::PresetAnimation* presetAnim = Legacy::FindPresetAnimation(eventId)) {
				auto& tables = GetAnimationTables();
				std::int32_t setID = Legacy::AnimationTables::GetSetID(presetAnim->Set, versionTSF);
				std::uint32_t firstAnim = (setID >= 0 ? tables.GetFirstAnim(setID) : 0);
				std::uint32_t frameCount, firstFrame;
				if (firstAnim != 0 && tables.GetAnimationFrames(firstAnim + presetAnim->Animation, frameCount, firstFrame)) {
					preset->curAnim = std::int16_t(firstAnim + presetAnim->Animation);
					preset->curFrame = firstFrame;
				}
				std::int32_t killSetID = Legacy::AnimationTables::GetSetID(presetAnim->KillSet, versionTSF);
				std::uint32_t killFirstAnim = (killSetID >= 0 ? tables.GetFirstAnim(killSetID) : 0);
				if (killFirstAnim != 0) {
					preset->killAnim = std::int16_t(killFirstAnim + presetAnim->KillAnimation);
				}
			}
			Legacy::InitPresetBullet(*preset);
			for (const Legacy::PresetLight& presetLight : Legacy::PresetLights) {
				if (presetLight.EventID == eventId) {
					preset->lightType = presetLight.LightType;
					preset->light = presetLight.Light;
				}
			}
			// The color of a gem, which it's drawn by (SPRITE::GEM, var[0] - 1), as measured in JJ2+
			switch (eventId) {
				case Legacy::aREDGEM: case Legacy::aRECTREDGEM: case Legacy::aREDGEMTEMP: preset->set_var(0, 1); break;
				case Legacy::aGREENGEM: case Legacy::aRECTGREENGEM: preset->set_var(0, 2); break;
				case Legacy::aBLUEGEM: case Legacy::aRECTBLUEGEM: preset->set_var(0, 3); break;
				case Legacy::aPURPLEGEM: preset->set_var(0, 4); break;
			}
			// The weapon (0 is the Blaster) of an ammo pickup, an ammo crate and a power-up in var[3], and the pickup a crate
			// gives in var[2], as the original game sets them - the pickups of weapons of scripts give ammo by it
			switch (eventId) {
				case Legacy::aGUN2AMMO3: preset->set_var(3, 1); break;
				case Legacy::aGUN3AMMO3: preset->set_var(3, 2); break;
				case Legacy::aGUN4AMMO3: case Legacy::aGUN5AMMO3: case Legacy::aGUN6AMMO3: case Legacy::aGUN7AMMO3:
				case Legacy::aGUN8AMMO3: case Legacy::aGUN9AMMO3:
					preset->set_var(3, 3 + (eventId - Legacy::aGUN4AMMO3));
					break;
				case Legacy::aGUN2AMMO15: preset->set_var(3, 1); preset->set_var(2, Legacy::aGUN2AMMO3); break;
				case Legacy::aGUN3AMMO15: preset->set_var(3, 2); preset->set_var(2, Legacy::aGUN3AMMO3); break;
				case Legacy::aGUN4AMMO15: case Legacy::aGUN5AMMO15: case Legacy::aGUN6AMMO15:
					preset->set_var(3, 3 + (eventId - Legacy::aGUN4AMMO15));
					preset->set_var(2, Legacy::aGUN4AMMO3 + (eventId - Legacy::aGUN4AMMO15));
					break;
				case Legacy::aGUN1POWER: case Legacy::aGUN2POWER: case Legacy::aGUN3POWER: case Legacy::aGUN4POWER:
				case Legacy::aGUN5POWER: case Legacy::aGUN6POWER:
					preset->set_var(3, eventId - Legacy::aGUN1POWER);
					break;
				case Legacy::aTNTPOWER: case Legacy::aGUN8POWER: case Legacy::aGUN9POWER:
					preset->set_var(3, 6 + (eventId - Legacy::aTNTPOWER));
					break;
			}
			// As measured in JJ2+, these never deactivate
			switch (eventId) {
				case Legacy::aROCK: case Legacy::aBRIDGE: case Legacy::aROTSMALLTREE: case Legacy::aCARROTUSPOLE:
				case Legacy::aPSYCHPOLE: case Legacy::aDIAMONDUSPOLE: case Legacy::aJUNGLEPOLE: preset->_deactivates = false; break;
			}
			// What a script changes of the template is told apart by this, see OnActorAdded()
			preset->_synced.Energy = preset->energy;
			preset->_synced.CurAnim = preset->curAnim;
			preset->_synced.CurFrame = preset->curFrame;
			preset->_synced.LightType = preset->lightType;
			preset->_synced.Light = preset->light;
		}
		preset->AddRef();
		return preset;
	}

	Legacy::jjOBJ* LevelScriptLoader::GetObjectById(std::int32_t objectId)
	{
		Legacy::jjOBJ* obj = (objectId > 0 && objectId < std::int32_t(_objectSlots.size()) ? EnsureObjectView(objectId) : nullptr);
		if (obj == nullptr) {
			// An object ID nothing has gets an inactive object
			void* mem = asAllocMem(sizeof(Legacy::jjOBJ));
			obj = new(mem) Legacy::jjOBJ();
			obj->objectID = std::int16_t(objectId);
			return obj;
		}
		obj->AddRef();
		return obj;
	}

	std::int32_t LevelScriptLoader::RegisterObject(const std::shared_ptr<Actors::ActorBase>& actor, Legacy::jjOBJ* object, std::uint8_t eventId)
	{
		if (_objectSlots.empty()) {
			// Object ID 0 is never used
			_objectSlots.push_back({});
		}

		// The lowest object ID that's free, as JJ2+ reuses them - the one of a crate that broke stays its (see BreakObject())
		std::int32_t objectId = 0;
		std::int32_t currentTick = GetGameTick();
		for (std::int32_t i = 1; i < std::int32_t(_objectSlots.size()); i++) {
			// The sparkle of a collected pickup keeps its object ID, as in JJ2+
			const Legacy::jjOBJ* previous = _objectSlots[i].Object;
			bool lingering = (previous != nullptr && previous->_lingerUntilTick != INT32_MIN && previous->_lingerUntilTick > currentTick);
			if (_objectSlots[i].Actor.expired() && !lingering && std::find(_brokenObjects.begin(), _brokenObjects.end(), i) == _brokenObjects.end()) {
				objectId = i;
				break;
			}
		}
		if (objectId == 0) {
			if (std::int32_t(_objectSlots.size()) >= jjObjectMax) {
				return 0;
			}
			objectId = std::int32_t(_objectSlots.size());
			_objectSlots.push_back({});
		}

		ObjectSlot& slot = _objectSlots[objectId];
		if (slot.Object != nullptr) {
			// The view of the object that had the ID before stays inactive for whoever holds it - with no behavior, which
			// would hold the script (a behavior of a class holding the objects in its arrays couldn't be collected)
			slot.Object->behavior = Legacy::aUNKNOWN;
			slot.Object->Release();
		}
		SetSlotActor(objectId, actor);
		slot.Object = object;
		slot.EventID = eventId;
		// An object of an event is made by the level
		slot.CreatorType = Legacy::cLEVEL;
		slot.CreatorID = 0;
		slot.SpawnTick = GetGameTick();
		bool firing = (actor.get() == _firingBullet.Shot);
		slot.SpreadSlot = (firing ? _firingBullet.SpreadSlot : NotSpread);
		slot.FireSpeed = (firing ? _firingBullet.FireSpeed : 0.0f);
		slot.GunspotOffsetY = (firing ? _firingBullet.GunspotOffsetY : 0.0f);
		slot.Upward = (firing && _firingBullet.Upward);
		slot.AimAngle = (firing ? _firingBullet.AimAngle : -1.0f);
		slot.OwnerPos = (firing ? _firingBullet.OwnerPos : Vector2f::Zero);
		slot.OwnerSpeedX = (firing ? _firingBullet.OwnerSpeedX : 0.0f);
		slot.OwnerFacingLeft = (firing && _firingBullet.OwnerFacingLeft);
		slot.Replica = (firing && _firingBullet.Replica);
		slot.ClientHits = (firing && _firingBullet.ClientHits);
		slot.CreatedByScript = false;
		if (object != nullptr) {
			object->objectID = std::int16_t(objectId);
		}

		jjObjectCount = std::max<std::int32_t>(jjObjectCount, objectId + 1);
		return objectId;
	}

	Legacy::jjOBJ* LevelScriptLoader::EnsureObjectView(std::int32_t objectId)
	{
		ObjectSlot& slot = _objectSlots[objectId];
		if (slot.Object != nullptr) {
			return slot.Object;
		}

		std::shared_ptr<Actors::ActorBase> actor = slot.Actor.lock();
		if (actor == nullptr) {
			return nullptr;
		}

		// An object is built from its template, as in JJ2+ - also one no script took yet (the color of a purple gem is of it),
		// with the event ID of the template, which a script can change (garbage cans made of GUNBARREL)
		void* mem = asAllocMem(sizeof(Legacy::jjOBJ));
		Legacy::jjOBJ* obj = new(mem) Legacy::jjOBJ();
		Legacy::jjOBJ* preset = GetObjectPreset(slot.EventID);
		obj->CopyTemplate(*preset);
		obj->objectID = std::int16_t(objectId);
		obj->_actor = actor;
		obj->creator = jjOBJ::PackCreator(slot.CreatorType, slot.CreatorID);
		Vector2f spawnPos = Legacy::ScriptObjectHost::GetSpawnPos(*actor);
		obj->xOrg = spawnPos.X;
		obj->yOrg = spawnPos.Y;
		obj->_delayedOrigin = (delayGeneratedCrateOrigins && actor->GetState(Actors::ActorState::IsFromGenerator) &&
			runtime_cast<Actors::Solid::GenericContainer>(actor.get()) != nullptr);
		Legacy::ScriptObjectHost::PullFromActor(this, *obj, *actor);
		if (runtime_cast<Actors::Weapons::ShotBase>(actor.get()) != nullptr) {
			// A shot freezes as its weapon does until a script changes `freeze` of it or its template (see PushToActor())
			obj->_synced.Freeze = Legacy::GetPresetBulletFreeze(slot.EventID);
		}
		// A bullet of a weapon whose bullets a script controls is made as JJ2+ fires it
		if (slot.SpreadSlot != NotSpread) {
			bool facingOnly = (slot.SpreadSlot == FacingSlot);
			Legacy::ScriptObjectHost::InitializeScriptedBullet(*obj, *preset, *actor, facingOnly ? std::int8_t(0) : slot.SpreadSlot, facingOnly, slot.FireSpeed, slot.GunspotOffsetY, slot.Upward, slot.AimAngle,
				slot.OwnerPos, slot.OwnerSpeedX, slot.OwnerFacingLeft, slot.Replica, slot.ClientHits);
		}
		// A pickup of the game has no speeds, those of the template are the behavior's (puppets walk by them,
		// they're food of the game)
		if ((preset->xSpeed != 0.0f || preset->ySpeed != 0.0f) && runtime_cast<Actors::Collectibles::CollectibleBase>(actor.get()) != nullptr) {
			obj->xSpeed = obj->_synced.XSpeed = preset->xSpeed;
			obj->ySpeed = obj->_synced.YSpeed = preset->ySpeed;
			obj->_movedByBehavior = true;
		}
		if (auto* spring = runtime_cast<Actors::Environment::Spring>(actor.get())) {
			// BEHAVIOR::SPRING launches by the speeds, those of a template are a spring of a script (any spring made vertical
			// by a negative ySpeed), and a script behavior runs it unfrozen
			Vector2f launchSpeed = Vector2f(preset->xSpeed, preset->ySpeed);
			if (launchSpeed != Vector2f::Zero) {
				spring->SetLegacyLaunchSpeed(launchSpeed);
			} else {
				launchSpeed = spring->GetLegacyLaunchSpeed();
			}
			if (preset->behavior.function != nullptr || preset->behavior.object != nullptr) {
				spring->Thaw();
			}
			obj->xSpeed = obj->_synced.XSpeed = launchSpeed.X;
			obj->ySpeed = obj->_synced.YSpeed = launchSpeed.Y;
			obj->_movedByBehavior = true;
		}
		if (auto* warp = runtime_cast<Actors::Environment::BonusWarp>(actor.get())) {
			// The coins it costs, as BEHAVIOR::WARP starts it (a burger booth shows the price and takes it by it)
			obj->set_var(0, warp->GetCost());
		} else if (actor->GetSpawnEventType() == EventType::CtfBase) {
			// The team
			obj->set_var(1, actor->GetSpawnEventParams()[0]);
		} else if (actor->GetSpawnEventType() == EventType::TriggerArea && runtime_cast<Legacy::ScriptSceneryObject>(actor.get()) != nullptr) {
			// As measured in JJ2+, the tile placed (0), the one it shows while off (2, the first frame of an animated one -
			// scripts compare it with tile IDs) and its trigger (3)
			Vector2i originTile = Legacy::ScriptObjectHost::GetOriginTile(*actor);
			auto* tileMap = _levelHandler->TileMap();
			std::int32_t tile = (tileMap != nullptr ? tileMap->GetPlacedTile(originTile.X, originTile.Y) : 0);
			obj->set_var(0, tile);
			obj->set_var(1, 1);
			obj->set_var(2, tileMap != nullptr ? tileMap->GetTriggeredTile(std::uint16_t(tile), false) : tile);
			obj->set_var(3, actor->GetSpawnEventParams()[0]);
		}
		preset->Release();
		// An object the level illuminates has the light JJ2+ gives it (see ScriptObjectHost::OwnsLights())
		if (actor->GetState(Actors::ActorState::Illuminated) && obj->lightType == obj->_synced.LightType) {
			obj->lightType = Legacy::lightLASER;
			obj->light = 1;
			obj->_synced.LightType = obj->lightType;
			obj->_synced.Light = obj->light;
		}
		// The light a light event has by its parameters, a behavior of a script changes it from there
		if (slot.EventID == Legacy::aSTEADYLIGHT || slot.EventID == Legacy::aPULZELIGHT) {
			Vector2i originTile = Legacy::ScriptObjectHost::GetOriginTile(*actor);
			std::uint32_t tileWord = GetOriginalEvent(originTile.X, originTile.Y);
			if ((tileWord & 0xFF) == slot.EventID) {
				// Type (3 bits) and size (7), in a pulsing one after the speed (8) and the phase (4) and with a size of 5 bits
				std::uint32_t params = tileWord >> Legacy::EventTranslator::ParamsShift;
				bool isPulse = (slot.EventID == Legacy::aPULZELIGHT);
				std::uint32_t type = (params >> (isPulse ? 12 : 0)) & 0x07;
				std::int32_t size = std::int32_t((params >> (isPulse ? 15 : 3)) & (isPulse ? 0x1F : 0x7F));
				obj->lightType = Legacy::EventLightTypes[type];
				// As measured in JJ2+, twice the size
				obj->light = std::int8_t(obj->lightType == Legacy::lightLASER ? 12 : (size == 0 ? 20 : std::min<std::int32_t>(size * 2, INT8_MAX)));
				obj->_synced.LightType = obj->lightType;
				obj->_synced.Light = obj->light;
			}
		}

		UpdateEnemyProjectileView(slot, *obj, *actor, true);

		slot.Object = obj;
		return obj;
	}

	void LevelScriptLoader::SetSlotActor(std::int32_t objectId, const std::shared_ptr<Actors::ActorBase>& actor)
	{
		ObjectSlot& slot = _objectSlots[objectId];
		if (slot.ActorKey != nullptr) {
			auto it = _objectIdsByActor.find(slot.ActorKey);
			if (it != _objectIdsByActor.end() && it->second == objectId) {
				_objectIdsByActor.erase(it);
			}
		}
		slot.Actor = actor;
		slot.ActorKey = actor.get();
		if (actor != nullptr) {
			_objectIdsByActor[actor.get()] = objectId;
		}
	}

	Legacy::jjOBJ* LevelScriptLoader::GetObjectView(Actors::ActorBase* actor)
	{
		auto it = _objectIdsByActor.find(actor);
		if (it == _objectIdsByActor.end()) {
			return nullptr;
		}
		// The entry may be of an object that's gone, whose memory another one has now
		ObjectSlot& slot = _objectSlots[it->second];
		std::shared_ptr<Actors::ActorBase> current = slot.Actor.lock();
		if (current.get() != actor) {
			return nullptr;
		}
		return EnsureObjectView(it->second);
	}

	void LevelScriptLoader::HostObject(Legacy::jjOBJ* obj, Actors::ActorBase* actor)
	{
		if (obj->_host == nullptr) {
			actor->SetUpdateOverride(std::make_unique<Legacy::ScriptObjectHost>(this, obj, actor));
		}
	}

	void LevelScriptLoader::RunNewObjectBehavior(std::int32_t objectId)
	{
		if (objectId <= 0 || objectId >= std::int32_t(_objectSlots.size())) {
			return;
		}
		std::shared_ptr<Actors::ActorBase> actor = _objectSlots[objectId].Actor.lock();
		Legacy::jjOBJ* obj = (actor != nullptr ? EnsureObjectView(objectId) : nullptr);
		if (obj == nullptr || (obj->behavior.function == nullptr && obj->behavior.object == nullptr)) {
			return;
		}
		HostObject(obj, actor.get());
		if (obj->_host != nullptr) {
			obj->_host->RunFirstTick();
		}
	}

	void LevelScriptLoader::SyncObjectsFromActors()
	{
		BreakObjects();
		ProcessActorSwaps();

		std::int32_t currentTick = GetGameTick();
		for (std::size_t i = 1; i < _objectSlots.size(); i++) {
			ObjectSlot& slot = _objectSlots[i];
			// A driven object and one a script controls entirely keep their views themselves
			if (slot.Object == nullptr || slot.Object->_host != nullptr || slot.Object->_wrapper != nullptr) {
				continue;
			}
			if (slot.Object->_lingerUntilTick != INT32_MIN && slot.Object->_lingerUntilTick <= currentTick) {
				// The sparkle of a collected pickup is over
				slot.Object->_lingerUntilTick = INT32_MIN;
			}
			if (std::shared_ptr<Actors::ActorBase> actor = slot.Actor.lock()) {
				if (actor->GetState(Actors::ActorState::IsDestroyed)) {
					// Gone, only the view tells what became of it, nothing goes to the object anymore
					Legacy::ScriptObjectHost::PullFromActor(this, *slot.Object, *actor);
					continue;
				}
				// What a behavior of another object wrote to it since (it runs between these syncs) goes to the object first,
				// it would be lost otherwise (a prop a boss threw is given its speed and behavior right after it's made)
				Legacy::ScriptObjectHost::PushToActor(*slot.Object, *actor, false);
				if (Legacy::ScriptObjectHost::NeedsHost(*slot.Object)) {
					HostObject(slot.Object, actor.get());
					continue;
				}
				Legacy::ScriptObjectHost::PullFromActor(this, *slot.Object, *actor);
				UpdateEnemyProjectileView(slot, *slot.Object, *actor, false);
			}
		}
	}

	void LevelScriptLoader::OnActorDestroyed(Actors::ActorBase* actor)
	{
		// What follows it is drawn until the next tick
		if (_worldCanvas != nullptr) {
			_worldCanvas->ReleaseAnchor(actor);
		}
		// A player standing on it would hang in the air (a rollback takes away also platforms of scripts)
		for (Actors::Player* player : _levelHandler->_players) {
			player->CancelCarryingObject(actor);
		}

		// The last look of the scripts at it before it's gone, the syncs may not see it destroyed (a collected pickup is a
		// sparkle a while then, see ScriptObjectHost::PullFromActor())
		auto it = _objectIdsByActor.find(actor);
		if (it == _objectIdsByActor.end() || it->second <= 0 || it->second >= std::int32_t(_objectSlots.size())) {
			return;
		}
		Legacy::jjOBJ* obj = _objectSlots[it->second].Object;
		if (obj != nullptr && obj->_host == nullptr && obj->_wrapper == nullptr) {
			Legacy::ScriptObjectHost::PullFromActor(this, *obj, *actor);
		}
	}

	void LevelScriptLoader::UpdateEnemyProjectileView(const ObjectSlot& slot, Legacy::jjOBJ& obj, Actors::ActorBase& actor, bool created)
	{
		const Legacy::EnemyProjectile* projectile = Legacy::FindEnemyProjectile(actor);
		if (projectile == nullptr) {
			return;
		}

		if (created) {
			obj.behavior = projectile->Behavior;
			obj.counterEnd = projectile->CounterEnd;
			obj.animSpeed = 1;
			obj._playerHandling = Legacy::hENEMYBULLET;
			if (projectile->KillSet != Legacy::mCOUNT) {
				std::int32_t setID = Legacy::AnimationTables::GetSetID(projectile->KillSet, versionTSF);
				std::uint32_t firstAnim = (setID >= 0 ? GetAnimationTables().GetFirstAnim(setID) : 0);
				obj.killAnim = std::uint16_t(firstAnim != 0 ? firstAnim + projectile->KillAnimation : 0);
			}
		}
		if (obj.state == Legacy::sKILL) {
			return;
		}

		// A new one is as JJ2+ has it before its behavior runs first, in the tick it's made in or the next one - which is
		// when the scripts of JJ2+ replace it, a bullet made for it takes the speed of its creator (see
		// ScriptLegacyObject::RunBullet()) - and it flies after that
		if (GetGameTick() - slot.SpawnTick <= 1) {
			obj.state = projectile->State;
			if (projectile->XSpeed != 0.0f) {
				obj.xSpeed = projectile->XSpeed;
				obj.xAcc = projectile->XAcc;
			}
		} else {
			obj.state = Legacy::sFLY;
		}
		// Nothing of it goes to the object of the game
		obj._synced.XSpeed = obj.xSpeed;
		obj._synced.State = obj.state;
	}

	void LevelScriptLoader::SyncObjectsToActors()
	{
		for (std::size_t i = 1; i < _objectSlots.size(); i++) {
			ObjectSlot& slot = _objectSlots[i];
			if (slot.Object == nullptr || slot.Object->_wrapper != nullptr) {
				continue;
			}
			std::shared_ptr<Actors::ActorBase> actor = slot.Actor.lock();
			if (actor == nullptr) {
				continue;
			}

			Legacy::ScriptObjectHost::UpdateSkin(*slot.Object);
			// A behavior of the script sees `STATE::KILL` first (see ScriptObjectHost::UpdateTick())
			const Legacy::jjBEHAVIOR& behavior = slot.Object->behavior;
			bool deferKill = (slot.Object->_host != nullptr && (behavior.function != nullptr || behavior.object != nullptr));
			Legacy::ScriptObjectHost::PushToActor(*slot.Object, *actor, deferKill);
			// A script gave a running object a behavior or an animation of its own, or handles its collisions
			if (slot.Object->_host == nullptr && Legacy::ScriptObjectHost::NeedsHost(*slot.Object)) {
				HostObject(slot.Object, actor.get());
			}
		}
	}

	void LevelScriptLoader::ReleaseObjects()
	{
		for (std::size_t i = 1; i < _objectSlots.size(); i++) {
			ObjectSlot& slot = _objectSlots[i];
			if (slot.Object == nullptr) {
				continue;
			}
			// An object the script drives stops, the script goes away
			if (slot.Object->_host != nullptr) {
				if (std::shared_ptr<Actors::ActorBase> actor = slot.Actor.lock()) {
					if (actor->GetUpdateOverride() == static_cast<Actors::IActorUpdateOverride*>(slot.Object->_host)) {
						actor->SetUpdateOverride(nullptr);
					}
				}
			}
			// No behavior holds the script anymore, also of a view a script still holds (puppets keep theirs in
			// arrays of the class of their behavior, the objects aren't seen by the collector of the script)
			slot.Object->behavior = Legacy::jjBEHAVIOR();
			slot.Object->Release();
			slot.Object = nullptr;
		}
		_objectSlots.clear();
		_objectIdsByActor.clear();

		for (Legacy::jjOBJ*& preset : _objectPresets) {
			if (preset != nullptr) {
				preset->behavior = Legacy::jjBEHAVIOR();
				preset->Release();
				preset = nullptr;
			}
		}
	}

	void LevelScriptLoader::DeleteObjectsOfScripts()
	{
		constexpr Actors::ActorState FromEventMap = Actors::ActorState::IsCreatedFromEventMap | Actors::ActorState::IsFromGenerator;
		for (std::size_t i = 1; i < _objectSlots.size(); i++) {
			ObjectSlot& slot = _objectSlots[i];
			std::shared_ptr<Actors::ActorBase> actor = slot.Actor.lock();
			if (actor == nullptr || actor->GetState(Actors::ActorState::IsDestroyed)) {
				// Gone with the checkpoint already, but not for the scripts yet - its behavior would run on (puppet
				// hands killed the puppets made again in the slots they knew, a pumpkin followed any object of its kid's slot)
				if (slot.Object != nullptr) {
					slot.Object->behavior = Legacy::aUNKNOWN;
				}
				continue;
			}
			if (actor->GetState(Actors::ActorState::PreserveOnRollback) || runtime_cast<Actors::Player>(actor.get()) != nullptr) {
				continue;
			}
			if ((actor->GetState() & FromEventMap) != Actors::ActorState::None) {
				// One of the event map a behavior of a script drives starts again when it's seen, its behavior made what's
				// gone now (series of gems)
				if (slot.Object != nullptr && slot.Object->_host != nullptr) {
					Legacy::ScriptObjectHost::DeactivateActor(*actor);
				}
				continue;
			}
			if (slot.Object != nullptr) {
				slot.Object->deleteObject();
			} else {
				Legacy::ScriptObjectHost::DeleteActor(*actor);
			}
		}
	}
}

#endif
