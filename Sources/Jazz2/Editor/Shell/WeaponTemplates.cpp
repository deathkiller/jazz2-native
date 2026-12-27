#include "WeaponTemplates.h"

#if defined(WITH_EDITOR)

#include <Containers/StringUtils.h>
#include <Core/Json/JsonDocument.h>
#include <Core/Json/JsonValue.h>
#include <Core/Json/JsonWriter.h>
#include <IO/FileSystem.h>

#include <algorithm>
#include <cmath>
#include <type_traits>

using namespace Death::Containers::Literals;
using namespace Death::IO;
using namespace Death::Json;

namespace Jazz2::Editor
{
	namespace
	{
		constexpr float DegreesPerRadian = 57.29578f;

		constexpr StringView WeaponTypeNames[] = { "Blaster"_s, "Bouncer"_s, "Freezer"_s, "Seeker"_s, "RF"_s, "Toaster"_s, "TNT"_s,
			"Pepper"_s, "Electro"_s, "Thunderbolt"_s };
		constexpr StringView StyleNames[] = { "Normal"_s, "Missile"_s, "Popcorn"_s, "Capped"_s };
		constexpr StringView SpreadNames[] = { "Normal"_s, "Double"_s, "Triple"_s, "DoubleOrTriple"_s, "DirectionAndAim"_s,
			"NormalOrDirectionAndAim"_s, "Pepper"_s, "NormalOrPepper"_s, "Toaster"_s };
		constexpr StringView TriggerNames[] = { "Contact"_s, "Proximity"_s, "Timer"_s };
		constexpr StringView LookNames[] = { "Sprite"_s, "Glow"_s, "Electro"_s, "Beam"_s };
		constexpr StringView FlipNames[] = { "Normal"_s, "Flipped"_s, "Random"_s };
		// The blocks a shot breaks are of the weapon it's fired from
		constexpr StringView OwnWeaponName = "Own"_s;

		ArrayView<const StringView> GetEnumNames(WeaponType) { return WeaponTypeNames; }
		ArrayView<const StringView> GetEnumNames(WeaponStyle) { return StyleNames; }
		ArrayView<const StringView> GetEnumNames(WeaponSpread) { return SpreadNames; }
		ArrayView<const StringView> GetEnumNames(ShotTrigger) { return TriggerNames; }
		ArrayView<const StringView> GetEnumNames(ShotLook) { return LookNames; }
		ArrayView<const StringView> GetEnumNames(ShotFlip) { return FlipNames; }

		template<class TOptions, class F>
		void VisitOptions(TOptions& o, F& f)
		{
			f("Allowed"_s, o.Allowed);
			f("AllowedPowerup"_s, o.AllowedPowerup);
			f("Maximum"_s, o.Maximum);
			f("Multiplier"_s, o.Multiplier);
			f("Infinite"_s, o.Infinite);
			f("Replenishes"_s, o.Replenishes);
			f("ComesFromGunCrates"_s, o.ComesFromGunCrates);
			f("ComesFromBirds"_s, o.ComesFromBirds);
			f("ComesFromBirdsPowerup"_s, o.ComesFromBirdsPowerup);
			f("ReplacedByShield"_s, o.ReplacedByShield);
			f("ReplacedByBubbles"_s, o.ReplacedByBubbles);
			f("DefaultSample"_s, o.DefaultSample);
			f("GemsLost"_s, o.GemsLost);
			f("GemsLostPowerup"_s, o.GemsLostPowerup);
			f("Style"_s, o.Style);
			f("Spread"_s, o.Spread);
			f("GradualAim"_s, o.GradualAim);
		}

		// The embedded sound of firing is "SoundFile", see ApplyCustomWeaponTemplate()
		template<class TFire, class F>
		void VisitFire(TFire& o, F& f)
		{
			f("Cooldown"_s, o.Cooldown);
			f("FastFireStep"_s, o.FastFireStep);
			f.Ammo("AmmoPerShot"_s, o.AmmoPerShot);
			f("ShotsPerFire"_s, o.ShotsPerFire);
			f.Angle("SpreadAngle"_s, o.SpreadAngle);
			f.Angle("RandomSpread"_s, o.RandomSpread);
			f("Recoil"_s, o.Recoil);
			f("AllowedInWater"_s, o.AllowedInWater);
			f("StandStill"_s, o.StandStill);
			f("Flare"_s, o.Flare);
			f("Sound"_s, o.Sound);
			f("LoopSound"_s, o.LoopSound);
		}

		template<class TShot, class F>
		void VisitShot(TShot& o, F& f)
		{
			f("Sprite"_s, o.Sprite);
			f("AltSprite"_s, o.AltSprite);
			f("Look"_s, o.Look);
			f("FlipX"_s, o.FlipX);
			f("FlipY"_s, o.FlipY);
			f("RotatesWithSpeed"_s, o.RotatesWithSpeed);
			f("Speed"_s, o.Speed);
			f("Acceleration"_s, o.Acceleration);
			f("InheritPlayerSpeed"_s, o.InheritPlayerSpeed);
			f("Gravity"_s, o.Gravity);
			f("Lifetime"_s, o.Lifetime);
			f("Strength"_s, o.Strength);
			f("Pierce"_s, o.Pierce);
			f("Bounces"_s, o.Bounces);
			f("Elasticity"_s, o.Elasticity);
			f("PassesWalls"_s, o.PassesWalls);
			f.Angle("HomingTurnRate"_s, o.HomingTurnRate);
			f("HomingRange"_s, o.HomingRange);
			f("FreezeDuration"_s, o.FreezeDuration);
			f("Thaws"_s, o.Thaws);
			f("DestroysBlocksAs"_s, o.DestroysBlocksAs);
			f("Trigger"_s, o.Trigger);
			f("TriggerRadius"_s, o.TriggerRadius);
			f("AreaRadius"_s, o.AreaRadius);
			f("AreaStrength"_s, o.AreaStrength);
			f("Knockback"_s, o.Knockback);
			f("Explosion"_s, o.Explosion);
			f("LightRadius"_s, o.LightRadius);
			f("LightIntensity"_s, o.LightIntensity);
		}

		// The file is written by hand, a fraction of a whole number is left out
		std::int32_t ReadInt(const JsonValue& value, std::int32_t fallback)
		{
			double number = value.AsDouble(fallback);
			return (number >= INT32_MIN && number <= INT32_MAX ? std::int32_t(number) : fallback);
		}

		// An angle converted to degrees isn't exactly the number that was typed, only the digits a float surely has are kept
		float RoundDigits(float value)
		{
			if (value == 0.0f) {
				return value;
			}
			double scale = std::pow(10.0, 6.0 - std::floor(std::log10(std::abs(double(value)))));
			return float(std::round(value * scale) / scale);
		}

		template<class T>
		bool ParseEnum(const JsonValue& value, T& result)
		{
			ArrayView<const StringView> names = GetEnumNames(T());
			if (value.IsString()) {
				StringView name = value.AsString();
				for (std::size_t i = 0; i < names.size(); i++) {
					if (StringUtils::equalsIgnoreCase(names[i], name)) {
						result = T(i);
						return true;
					}
				}
				return false;
			}
			std::int32_t number = ReadInt(value, -1);
			if (number < 0 || number >= std::int32_t(names.size())) {
				return false;
			}
			result = T(number);
			return true;
		}

		struct TemplateReader
		{
			const JsonValue& Object;
			StringView Directory;
			Function<std::int32_t(const WeaponTemplateImage&)>& AddImage;
			bool& Failed;

			template<class T>
			void operator()(StringView name, T& field)
			{
				const JsonValue& value = Object[name];
				if (!value.IsNull()) {
					Read(value, field);
				}
			}

			void Angle(StringView name, float& field)
			{
				field = Object.GetFloat(name, field * DegreesPerRadian) / DegreesPerRadian;
			}

			void Ammo(StringView name, std::uint16_t& field)
			{
				float rounds = Object.GetFloat(name, float(field) / 256.0f);
				field = std::uint16_t(std::clamp<std::int32_t>(std::int32_t(std::round(rounds * 256.0f)), 0, UINT16_MAX));
			}

			void Read(const JsonValue& value, bool& field)
			{
				field = value.AsBool(field);
			}

			void Read(const JsonValue& value, float& field)
			{
				field = value.AsFloat(field);
			}

			void Read(const JsonValue& value, std::int32_t& field)
			{
				field = ReadInt(value, field);
			}

			void Read(const JsonValue& value, std::uint8_t& field)
			{
				field = std::uint8_t(std::clamp<std::int32_t>(ReadInt(value, field), 0, UINT8_MAX));
			}

			void Read(const JsonValue& value, std::uint16_t& field)
			{
				field = std::uint16_t(std::clamp<std::int32_t>(ReadInt(value, field), 0, UINT16_MAX));
			}

			void Read(const JsonValue& value, String& field)
			{
				value.TryGet(field);
			}

			template<class T, typename std::enable_if<std::is_enum<T>::value, int>::type = 0>
			void Read(const JsonValue& value, T& field)
			{
				ParseEnum(value, field);
			}

			void Read(const JsonValue& value, WeaponType& field)
			{
				if (value.IsString() && StringUtils::equalsIgnoreCase(value.AsString(), OwnWeaponName)) {
					field = WeaponType::Unknown;
				} else {
					ParseEnum(value, field);
				}
			}

			// An animation of the game, or an image file next to the template, empty for the sprite of the weapon of the game
			void Read(const JsonValue& value, WeaponSprite& field)
			{
				WeaponSprite sprite;
				StringView metadata = value.GetString("Metadata"_s);
				StringView file = value.GetString("File"_s);
				if (!metadata.empty()) {
					sprite.Metadata = metadata;
					sprite.AnimState = value.GetUInt32("AnimState"_s, 0);
				} else if (!file.empty()) {
					WeaponTemplateImage image;
					image.Path = fs::CombinePath(Directory, file);
					image.FrameColumns = std::max<std::int32_t>(ReadInt(value["Columns"_s], 0), 0);
					image.FrameRows = std::max<std::int32_t>(ReadInt(value["Rows"_s], 0), 0);
					image.FrameCount = std::max<std::int32_t>(ReadInt(value["Frames"_s], 0), 0);
					image.FrameRate = value.GetFloat("FrameRate"_s, image.FrameRate);
					image.HasHotspot = (value["HotspotX"_s].IsNumber() || value["HotspotY"_s].IsNumber());
					image.HotspotX = ReadInt(value["HotspotX"_s], 0);
					image.HotspotY = ReadInt(value["HotspotY"_s], 0);
					sprite.Image = AddImage(image);
					if (sprite.Image < 0) {
						Failed = true;
						return;
					}
				}
				field = Death::move(sprite);
			}
		};

		struct TemplateWriter
		{
			JsonValue& Object;
			const WeaponsDescription& Weapons;
			Function<String(std::int32_t)>& ImageFile;

			template<class T>
			void operator()(StringView name, const T& field)
			{
				JsonValue value = Write(field);
				if (!value.IsNull()) {
					Object.Set(name, Death::move(value));
				}
			}

			void Angle(StringView name, float field)
			{
				Object.Set(name, RoundDigits(field * DegreesPerRadian));
			}

			void Ammo(StringView name, std::uint16_t field)
			{
				Object.Set(name, double(field) / 256.0);
			}

			JsonValue Write(bool field)
			{
				return field;
			}

			JsonValue Write(float field)
			{
				return field;
			}

			JsonValue Write(std::int32_t field)
			{
				return field;
			}

			JsonValue Write(std::uint8_t field)
			{
				return field;
			}

			JsonValue Write(std::uint16_t field)
			{
				return field;
			}

			JsonValue Write(const String& field)
			{
				return (field.empty() ? JsonValue() : JsonValue(field));
			}

			template<class T, typename std::enable_if<std::is_enum<T>::value, int>::type = 0>
			JsonValue Write(T field)
			{
				ArrayView<const StringView> names = GetEnumNames(T());
				std::size_t index = std::size_t(field);
				return (index < names.size() ? JsonValue(names[index]) : JsonValue());
			}

			JsonValue Write(WeaponType field)
			{
				return (field == WeaponType::Unknown ? JsonValue(OwnWeaponName) : Write<WeaponType>(field));
			}

			JsonValue Write(const WeaponSprite& field)
			{
				JsonValue value;
				if (!field.Metadata.empty()) {
					value.Set("Metadata"_s, field.Metadata);
					value.Set("AnimState"_s, field.AnimState);
				} else if (field.Image >= 0 && field.Image < std::int32_t(Weapons.Images.size())) {
					String file = ImageFile(field.Image);
					if (file.empty()) {
						return {};
					}
					const WeaponImage& image = Weapons.Images[field.Image];
					value.Set("File"_s, file);
					value.Set("Columns"_s, image.FrameColumns);
					value.Set("Rows"_s, image.FrameRows);
					value.Set("Frames"_s, image.FrameCount);
					value.Set("FrameRate"_s, image.FrameRate);
					value.Set("HotspotX"_s, image.HotspotX);
					value.Set("HotspotY"_s, image.HotspotY);
				}
				return value;
			}
		};
	}

	bool ReadCustomWeaponTemplate(JsonElement value, StringView sourcePath, CustomWeaponTemplate& result)
	{
		if (!StringUtils::equalsIgnoreCase(value.GetString("Kind"_s), "Custom"_s)) {
			return false;
		}
		result.Name = value.GetString("Name"_s);
		result.SourcePath = sourcePath;
		StringView image = value.GetString("Image"_s);
		result.Image = (image.empty() ? String() : fs::CombinePath(fs::GetDirectoryName(sourcePath), image));
		result.BasedOn = WeaponType::Blaster;
		result.Description = std::make_shared<JsonValue>(value);
		ParseEnum((*result.Description)["BasedOn"_s], result.BasedOn);
		return true;
	}

	bool ApplyCustomWeaponTemplate(const CustomWeaponTemplate& weaponTemplate, WeaponDefinition& weapon,
		Function<std::int32_t(const WeaponTemplateImage&)>&& addImage, Function<std::int32_t(StringView)>&& addSound)
	{
		if (weaponTemplate.Description == nullptr) {
			return false;
		}
		const JsonValue& value = *weaponTemplate.Description;
		String directory = fs::GetDirectoryName(weaponTemplate.SourcePath);
		bool failed = false;

		StringView name = value.GetString("Name"_s);
		if (!name.empty()) {
			weapon.Name = name;
		}
		CustomWeaponOptions& custom = weapon.GetCustom();
		TemplateReader reader{value, directory, addImage, failed};
		reader("StartAmmo"_s, weapon.StartAmmo);
		reader("HudIcon"_s, custom.HudIcon);
		reader("HudIconPowered"_s, custom.HudIconPowered);
		reader("Pickup"_s, custom.Pickup);
		TemplateReader options{value["Options"_s], directory, addImage, failed};
		VisitOptions(weapon.Options, options);

		const JsonValue& fireValue = value["Fire"_s];
		TemplateReader fire{fireValue, directory, addImage, failed};
		VisitFire(custom.Fire, fire);
		StringView soundFile = fireValue.GetString("SoundFile"_s);
		if (!soundFile.empty()) {
			custom.Fire.SoundIndex = addSound(fs::CombinePath(directory, soundFile));
			failed |= (custom.Fire.SoundIndex < 0);
		} else if (fireValue["Sound"_s].IsString()) {
			custom.Fire.SoundIndex = -1;
		}

		// The powered-up shot is as the usual one, with what it changes of it
		const JsonValue& shotValue = value["Shot"_s];
		const JsonValue& poweredValue = value["ShotPowered"_s];
		TemplateReader shot{shotValue, directory, addImage, failed};
		VisitShot(custom.Shot, shot);
		if (shotValue.IsObject() || poweredValue.IsObject()) {
			custom.ShotPowered = custom.Shot;
		}
		TemplateReader powered{poweredValue, directory, addImage, failed};
		VisitShot(custom.ShotPowered, powered);
		return !failed;
	}

	void WriteCustomWeaponTemplate(const WeaponDefinition& weapon, const WeaponsDescription& weapons,
		Function<String(std::int32_t)>&& imageFile, Function<String(std::int32_t)>&& soundFile, JsonValue& result)
	{
		result = JsonValue::MakeObject();
		result.Set("Kind"_s, "Custom"_s);
		const CustomWeaponOptions& custom = weapon.GetCustom();
		TemplateWriter writer{result, weapons, imageFile};
		writer("Name"_s, weapon.Name);
		if (custom.BasedOn != WeaponType::Unknown) {
			writer("BasedOn"_s, custom.BasedOn);
		}
		writer("StartAmmo"_s, weapon.StartAmmo);
		writer("HudIcon"_s, custom.HudIcon);
		writer("HudIconPowered"_s, custom.HudIconPowered);
		writer("Pickup"_s, custom.Pickup);

		JsonValue options;
		TemplateWriter optionsWriter{options, weapons, imageFile};
		VisitOptions(weapon.Options, optionsWriter);
		result.Set("Options"_s, Death::move(options));

		JsonValue fire;
		TemplateWriter fireWriter{fire, weapons, imageFile};
		VisitFire(custom.Fire, fireWriter);
		if (custom.Fire.SoundIndex >= 0 && custom.Fire.SoundIndex < std::int32_t(weapons.Sounds.size())) {
			String file = soundFile(custom.Fire.SoundIndex);
			if (!file.empty()) {
				fire.Set("SoundFile"_s, file);
			}
		}
		result.Set("Fire"_s, Death::move(fire));

		JsonValue shot;
		TemplateWriter shotWriter{shot, weapons, imageFile};
		VisitShot(custom.Shot, shotWriter);
		result.Set("Shot"_s, Death::move(shot));
		JsonValue powered;
		TemplateWriter poweredWriter{powered, weapons, imageFile};
		VisitShot(custom.ShotPowered, poweredWriter);
		result.Set("ShotPowered"_s, Death::move(powered));
	}

	String WriteWeaponTemplateFile(const JsonValue& value)
	{
		return value.ToString(JsonWriteFlags::Indented);
	}
}

#endif
