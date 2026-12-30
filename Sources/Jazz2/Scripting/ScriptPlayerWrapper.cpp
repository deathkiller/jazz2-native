#if defined(WITH_ANGELSCRIPT)

#include "ScriptPlayerWrapper.h"
#include "LevelScriptLoader.h"
#include "RegisterArray.h"
#include "../ILevelHandler.h"

#include <algorithm>

using namespace Jazz2::Actors;

#define AsClassName "Player"

namespace Jazz2::Scripting
{
	ScriptPlayerWrapper::ScriptPlayerWrapper(LevelScriptLoader* levelScripts, std::int32_t playerIndex)
		: _levelScripts(levelScripts), _refCount(1)
	{
		auto players = levelScripts->GetPlayers();
		_player = (playerIndex < players.size() ? players[playerIndex] : nullptr);
	}

	ScriptPlayerWrapper::ScriptPlayerWrapper(LevelScriptLoader* levelScripts, Player* player)
		: _levelScripts(levelScripts), _refCount(1), _player(player)
	{
	}

	ScriptPlayerWrapper::~ScriptPlayerWrapper()
	{
	}

	void ScriptPlayerWrapper::RegisterFactory(asIScriptEngine* engine)
	{
		std::int32_t r;
		r = engine->RegisterObjectType(AsClassName, 0, asOBJ_REF); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectBehaviour(AsClassName, asBEHAVE_FACTORY, AsClassName " @f(int = 0)", asFUNCTION(ScriptPlayerWrapper::Factory), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectBehaviour(AsClassName, asBEHAVE_ADDREF, "void f()", asMETHOD(ScriptPlayerWrapper, AddRef), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectBehaviour(AsClassName, asBEHAVE_RELEASE, "void f()", asMETHOD(ScriptPlayerWrapper, Release), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, AsClassName " &opAssign(const " AsClassName " &in)", asMETHOD(ScriptPlayerWrapper, operator=), asCALL_THISCALL); RETURN_ASSERT(r >= 0);

		r = engine->RegisterObjectMethod(AsClassName, "bool get_IsInGame() const property", asMETHOD(ScriptPlayerWrapper, asIsInGame), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "int get_GetIndex() const property", asMETHOD(ScriptPlayerWrapper, asGetIndex), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "int get_GetPlayerType() const property", asMETHOD(ScriptPlayerWrapper, asGetPlayerType), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "float get_X() const property", asMETHOD(ScriptPlayerWrapper, asGetX), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "float get_Y() const property", asMETHOD(ScriptPlayerWrapper, asGetY), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "float get_SpeedX() const property", asMETHOD(ScriptPlayerWrapper, asGetSpeedX), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "float get_SpeedY() const property", asMETHOD(ScriptPlayerWrapper, asGetSpeedY), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "int get_Health() const property", asMETHOD(ScriptPlayerWrapper, asGetHealth), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "int get_Lives() const property", asMETHOD(ScriptPlayerWrapper, asGetLives), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "int get_FoodEaten() const property", asMETHOD(ScriptPlayerWrapper, asGetFoodEaten), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "int get_Score() const property", asMETHOD(ScriptPlayerWrapper, asGetScore), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "void set_Score(int) property", asMETHOD(ScriptPlayerWrapper, asSetScore), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "uint16 get_Layer() const property", asMETHOD(ScriptPlayerWrapper, asGetLayer), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "void set_Layer(uint16) property", asMETHOD(ScriptPlayerWrapper, asSetLayer), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "bool get_WeaponAllowed() const property", asMETHOD(ScriptPlayerWrapper, asGetWeaponAllowed), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "void set_WeaponAllowed(bool) property", asMETHOD(ScriptPlayerWrapper, asSetWeaponAllowed), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "int get_WeaponAmmo(int) const property", asMETHOD(ScriptPlayerWrapper, asGetWeaponAmmo), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "void set_WeaponAmmo(int, int) property", asMETHOD(ScriptPlayerWrapper, asSetWeaponAmmo), asCALL_THISCALL); RETURN_ASSERT(r >= 0);

		r = engine->RegisterObjectMethod(AsClassName, "void DecreaseHealth(int)", asMETHOD(ScriptPlayerWrapper, asDecreaseHealth), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "void MoveTo(float, float)", asMETHOD(ScriptPlayerWrapper, asMoveTo), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "void WarpTo(float, float)", asMETHOD(ScriptPlayerWrapper, asWarpTo), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "void MoveBy(float, float)", asMETHOD(ScriptPlayerWrapper, asMoveBy), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "void PlaySfx(const string &in, float = 1.0, float = 1.0)", asMETHOD(ScriptPlayerWrapper, asPlaySfx), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "void SetAnimation(int)", asMETHOD(ScriptPlayerWrapper, asSetAnimationState), asCALL_THISCALL); RETURN_ASSERT(r >= 0);

		r = engine->RegisterObjectMethod(AsClassName, "void MorphTo(int)", asMETHOD(ScriptPlayerWrapper, asMorphTo), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectMethod(AsClassName, "void MorphRevert()", asMETHOD(ScriptPlayerWrapper, asMorphRevert), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
	}

	ScriptPlayerWrapper* ScriptPlayerWrapper::Factory(std::int32_t playerIndex)
	{
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();

		void* mem = asAllocMem(sizeof(ScriptPlayerWrapper));
		return new(mem) ScriptPlayerWrapper(owner, playerIndex);
	}

	void ScriptPlayerWrapper::AddRef()
	{
		_refCount++;
	}

	void ScriptPlayerWrapper::Release()
	{
		if (--_refCount == 0) {
			this->~ScriptPlayerWrapper();
			asFreeMem(this);
		}
	}

	bool ScriptPlayerWrapper::HasPlayer() const
	{
		// The player may have left since the script got it
		auto players = _levelScripts->GetPlayers();
		return (_player != nullptr && std::find(players.begin(), players.end(), _player) != players.end());
	}

	bool ScriptPlayerWrapper::asIsInGame() const
	{
		return (HasPlayer());
	}

	std::int32_t ScriptPlayerWrapper::asGetIndex() const
	{
		return (HasPlayer() ? _player->_playerIndex : -1);
	}

	std::int32_t ScriptPlayerWrapper::asGetPlayerType() const
	{
		return (HasPlayer() ? (std::int32_t)_player->_playerType : -1);
	}

	float ScriptPlayerWrapper::asGetX() const
	{
		return (HasPlayer() ? _player->_pos.X : -1);
	}

	float ScriptPlayerWrapper::asGetY() const
	{
		return (HasPlayer() ? _player->_pos.Y : -1);
	}

	float ScriptPlayerWrapper::asGetSpeedX() const
	{
		return (HasPlayer() ? _player->_speed.X : -1);
	}

	float ScriptPlayerWrapper::asGetSpeedY() const
	{
		return (HasPlayer() ? _player->_speed.Y : -1);
	}

	std::int32_t ScriptPlayerWrapper::asGetHealth() const
	{
		return (HasPlayer() ? _player->_health : -1);
	}

	std::int32_t ScriptPlayerWrapper::asGetLives() const
	{
		return (HasPlayer() ? _player->_lives : -1);
	}

	std::int32_t ScriptPlayerWrapper::asGetFoodEaten() const
	{
		return (HasPlayer() ? _player->_inventory.FoodEaten : -1);
	}

	std::int32_t ScriptPlayerWrapper::asGetScore() const
	{
		return (HasPlayer() ? _player->_score : -1);
	}

	void ScriptPlayerWrapper::asSetScore(std::int32_t value)
	{
		if (HasPlayer()) {
			_player->_score = value;
		}
	}

	std::uint16_t ScriptPlayerWrapper::asGetLayer() const
	{
		return (HasPlayer() ? _player->_renderer.GetLayer() : 0);
	}

	void ScriptPlayerWrapper::asSetLayer(std::uint16_t value)
	{
		if (HasPlayer()) {
			_player->_renderer.SetLayer(value);
		}
	}

	bool ScriptPlayerWrapper::asGetWeaponAllowed() const
	{
		return (HasPlayer() && _player->_weaponAllowed);
	}

	void ScriptPlayerWrapper::asSetWeaponAllowed(bool value)
	{
		if (HasPlayer()) {
			_player->_weaponAllowed = value;
		}
	}

	std::int32_t ScriptPlayerWrapper::asGetWeaponAmmo(std::int32_t weaponType) const
	{
		if (!HasPlayer() || weaponType < 0 || weaponType >= (std::int32_t)WeaponType::Count) {
			return -1;
		}
		// Scripts know UINT16_MAX as unlimited, so a finite 65535 reads as 65534
		std::uint32_t ammo = _player->_inventory.WeaponAmmo[weaponType];
		return (ammo == Actors::Player::AmmoUnlimited ? UINT16_MAX : std::int32_t(ammo == UINT16_MAX ? UINT16_MAX - 1 : ammo));
	}

	void ScriptPlayerWrapper::asSetWeaponAmmo(std::int32_t weaponType, std::int32_t value)
	{
		if (HasPlayer() && weaponType >= 0 && weaponType < (std::int32_t)WeaponType::Count) {
			// Without the 999 limit, the ammo has to fit the 16-bit packets, but ammo kept from before can still go down
			std::uint32_t& ammo = _player->_inventory.WeaponAmmo[weaponType];
			std::uint32_t maxAmmo = (_player->IsExtendedAmmoLimit() ? Actors::Player::AmmoUnlimited - 1 : UINT16_MAX - 1);
			if (ammo != Actors::Player::AmmoUnlimited) {
				maxAmmo = std::max(maxAmmo, ammo);
			}
			ammo = (value == UINT16_MAX || value == -1
				? Actors::Player::AmmoUnlimited : std::min<std::uint32_t>(std::uint32_t(std::max(value, 0)), maxAmmo));
		}
	}

	void ScriptPlayerWrapper::asDecreaseHealth(std::int32_t amount)
	{
		if (HasPlayer()) {
			_player->DecreaseHealth(amount);
		}
	}

	void ScriptPlayerWrapper::asMoveTo(float x, float y)
	{
		if (HasPlayer()) {
			_player->WarpToPosition(Vector2f(x, y), WarpFlags::Fast);
		}
	}

	void ScriptPlayerWrapper::asWarpTo(float x, float y)
	{
		if (HasPlayer()) {
			_player->WarpToPosition(Vector2f(x, y), WarpFlags::Default);
		}
	}

	void ScriptPlayerWrapper::asMoveBy(float x, float y)
	{
		if (HasPlayer()) {
			_player->WarpToPosition(Vector2f(_player->_pos.X + x, _player->_pos.Y + y), WarpFlags::Fast);
		}
	}

	void ScriptPlayerWrapper::asPlaySfx(const String& identifier, float gain, float pitch)
	{
		if (HasPlayer()) {
			_player->PlayPlayerSfx(identifier, gain, pitch);
		}
	}

	void ScriptPlayerWrapper::asSetAnimationState(std::int32_t state)
	{
		if (HasPlayer()) {
			_player->SetAnimation((AnimState)state);
		}
	}

	void ScriptPlayerWrapper::asMorphTo(std::int32_t playerType)
	{
		if (HasPlayer()) {
			_player->MorphTo((PlayerType)playerType);
		}
	}

	void ScriptPlayerWrapper::asMorphRevert()
	{
		if (HasPlayer()) {
			_player->MorphRevert();
		}
	}
}

#endif