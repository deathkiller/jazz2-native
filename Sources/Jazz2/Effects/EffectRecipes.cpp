#include "EffectSystem.h"
#include "../PreferencesCache.h"
#include "../ContentResolver.h"
#include "../Resources.h"
#include "../Actors/ActorBase.h"

#include "../../nCine/CommonConstants.h"
#include "../../nCine/Base/Algorithms.h"
#include "../../nCine/Graphics/Texture.h"

#include <algorithm>
#include <cmath>

// Recipes adapted from pixelfx (https://github.com/patch-gg/pixelfx), MIT License, Copyright (c) 2026 Patch and Hugo Duprez

namespace Jazz2::Effects
{
	namespace
	{
		// Gravity of the recipes is 950 px/s^2, everything here is per frame (1/60 s)
		constexpr float Gravity = 950.0f / 3600.0f;

		Vector2f FromAngle(float angle, float length)
		{
			float s, c;
			sincosApprox(angle, s, c);
			return Vector2f(c * length, s * length);
		}
	}

	void EffectSystem::Spawn(const EffectEvent& e)
	{
		switch (e.Kind) {
			case EffectKind::Ricochet: SpawnRicochet(e); break;
			case EffectKind::MuzzleFlash:
			case EffectKind::MuzzleSmoke: SpawnMuzzleFlash(e); break;
		}
	}

	void EffectSystem::SpawnSparks(Vector2f pos, float angle, float spread, std::int32_t count, float minSpeed, float maxSpeed,
		float minLife, float maxLife, EffectLook look, std::uint16_t depth, float alpha)
	{
		const bool translucent = (alpha < 1.0f);
		const bool withGlow = (!translucent && PreferencesCache::Particles != ParticleQuality::Low);
		count = ScaleCount(count);
		for (std::int32_t i = 0; i < count; i++) {
			Vector2f speed = FromAngle(angle + _random.FastFloat(-spread, spread), _random.FastFloat(minSpeed, maxSpeed) / 60.0f);
			if (Particle* p = AddParticle(ParticleKind::Spark, pos, speed, _random.FastFloat(minLife, maxLife) * 60.0f, look, depth)) {
				p->Drag = 2.2f / 60.0f;
				p->Gravity = 0.45f * Gravity;
				p->Alpha = alpha;
				p->Flags = FlagBounce | (withGlow && (i % 3) == 0 ? FlagGlow : 0) | (translucent ? FlagTranslucent : 0);
			}
		}
	}

	void EffectSystem::SpawnRicochet(const EffectEvent& e)
	{
		const float scale = e.Scale;
		// The hit flares along the direction the shot glances off to
		const float out = e.AngleOut;
		// Splinters of ice are translucent
		const float alpha = (e.Look == EffectLook::Frost ? 0.6f : 1.0f);

		Star& star = _stars.emplace_back();
		star.Pos = e.Pos;
		star.Angle = out;
		star.Age = 0.0f;
		star.Scale = scale;
		star.Alpha = alpha;
		star.Depth = e.Depth;
		star.Look = e.Look;
		// The long ray first, then the stub behind it, the arms across and two short diagonals
		static constexpr float SpikeAngles[] = { 0.0f, fPi, fPiOver2, -fPiOver2, 0.8f, -0.8f };
		static constexpr float SpikeLengths[] = { 15.0f, 4.0f, 7.5f, 5.0f, 3.0f, 3.0f };
		star.SpikeCount = 6;
		for (std::int32_t i = 0; i < 6; i++) {
			star.SpikeAngle[i] = out + SpikeAngles[i] + _random.FastFloat(-0.1f, 0.1f);
			star.SpikeLength[i] = SpikeLengths[i] * _random.FastFloat(0.9f, 1.1f) * scale;
			star.SpikeWidth[i] = (i == 0 ? 2.2f : 1.4f);
		}

		SpawnSparks(e.Pos, out - 0.15f, 0.6f, 12, 170.0f * 0.8f * scale, 360.0f * 0.8f * scale, 0.4f, 0.75f, e.Look, e.Depth, alpha);

		std::int32_t chipCount = ScaleCount(6);
		for (std::int32_t i = 0; i < chipCount; i++) {
			Vector2f speed = FromAngle(out + _random.FastFloat(-0.8f, 0.8f), _random.FastFloat(70.0f, 170.0f) / 60.0f);
			speed.Y -= _random.FastFloat(30.0f, 80.0f) / 60.0f;
			if (Particle* p = AddParticle(ParticleKind::Chip, e.Pos, speed, _random.FastFloat(0.5f, 0.8f) * 60.0f, e.Look, e.Depth)) {
				p->Gravity = Gravity;
				p->Drag = 0.8f / 60.0f;
				p->Alpha = alpha;
				p->Flags = FlagBounce;
				p->Shade = 1 + (std::uint8_t)(i % 3);
			}
		}

		AddPulse(e.Pos, 5.0f, 0.8f, 0.6f, 40.0f * scale);
	}

	void EffectSystem::SpawnMuzzleFlash(const EffectEvent& e)
	{
		const float scale = e.Scale;
		Vector2f dir = FromAngle(e.AngleIn, 1.0f);
		// Everything leaves the muzzle with the motion of the shooter on top
		const Vector2f shooterSpeed = (e.Anchor != nullptr ? e.Anchor->GetSpeed() : Vector2f::Zero);

		// A weapon whose flash is still its sprite gets only the smoke
		if (e.Kind == EffectKind::MuzzleFlash) {
			SpawnFlash(e, dir);
			const std::size_t first = _particles.size();
			SpawnSparks(e.Pos, e.AngleIn, 0.3f, 6, 180.0f, 400.0f, 0.04f, 0.1f, e.Look, e.Depth);

			std::int32_t emberCount = ScaleCount(5);
			for (std::int32_t i = 0; i < emberCount; i++) {
				Vector2f speed = FromAngle(e.AngleIn + _random.FastFloat(-0.35f, 0.25f), _random.FastFloat(60.0f, 160.0f) / 60.0f);
				if (Particle* p = AddParticle(ParticleKind::Mote, e.Pos, speed, _random.FastFloat(0.25f, 0.5f) * 60.0f, e.Look, e.Depth)) {
					p->Drag = 2.0f / 60.0f;
					p->Flags = FlagAdditive;
					p->Shade = 2;
				}
			}
			for (std::size_t i = first; i < _particles.size(); i++) {
				_particles[i].Speed += shooterSpeed;
			}
		}

		// A puff of gas forward, then a chain of wisps that push out, slow down and curl up and back over the muzzle;
		// every shot turns, reaches, curls and rises a bit differently. The puffs are larger than in the recipe, as
		// soft discs look smaller. The cloud drifts as one with the motion the shooter gave it, see UpdateEmitters()
		constexpr float PuffScale = 1.65f;
		// Smoke that still hangs at the muzzle is heated by the shot, it rises faster, spreads into a thinner haze and
		// clears sooner
		constexpr float HeatRadius = 24.0f;
		const Vector2f blastPos = e.Pos + dir * 6.0f;
		float crowd = 0.0f;
		for (Particle& p : _particles) {
			if (p.Kind != ParticleKind::Puff || p.Age < 0.0f) {
				continue;
			}
			const float sqrDistance = (p.Pos - blastPos).SqrLength();
			if (sqrDistance >= HeatRadius * HeatRadius) {
				continue;
			}
			const float heat = 1.0f - std::sqrt(sqrDistance) / HeatRadius;
			crowd += heat * (1.0f - p.Age / p.Life);
			p.Gravity = std::min(p.Gravity, std::max(p.Gravity - heat * (4.0f / 3600.0f), -26.0f / 3600.0f));
			p.SizeEnd = std::max(p.SizeEnd, std::min(p.SizeEnd + heat * 1.2f * scale, 14.0f * scale));
			p.Timer = std::max(p.Timer, heat);
			p.Alpha *= 1.0f - 0.2f * heat;
			p.Life -= 0.2f * heat * (p.Life - p.Age);
		}
		// How much of it there is, the more the further the new gas punches through and the less of it curls back
		crowd = std::min(crowd / 5.0f, 1.0f);

		const std::uint16_t emitter = AddEmitter(e.Anchor, e.Pos);
		// In a fast fall the air tears the smoke apart, the puffs scatter, swell and thin out
		const float fall = std::clamp((shooterSpeed.Y - 2.0f) / 6.0f, 0.0f, 1.0f);
		// A gun on the move, or one fired into its own smoke, lays thinner smoke over more room: the chain of wisps
		// bends off its line, each wisp next to the one before it, so the smoke spreads in one piece. Only a moving gun
		// lets them out apart, from a still one they all leave the muzzle and part on their way
		const float move = std::clamp((std::abs(shooterSpeed.X) - 0.5f) / 2.5f, 0.0f, 1.0f);
		const float loose = std::max(move, crowd);
		const float thin = (1.0f - 0.25f * fall) * (1.0f - 0.2f * move) * (1.0f - 0.25f * crowd);
		float wanderPhase[4], wanderRate[4];
		for (std::int32_t i = 0; i < 4; i++) {
			wanderPhase[i] = _random.FastFloat(0.0f, fTwoPi);
			wanderRate[i] = _random.FastFloat(1.5f, 3.0f);
		}
		const float side = (dir.X < 0.0f ? -1.0f : 1.0f);
		const float reach = _random.FastFloat(0.75f + 0.15f * crowd, 1.25f - 0.15f * crowd) * (1.0f + 0.3f * crowd);
		const float curlScale = _random.FastFloat(0.6f, 1.4f) * (1.0f - 0.4f * crowd);
		const float riseScale = _random.FastFloat(0.5f, 1.8f);
		// Shot upwards, the smoke has no side to curl to
		const bool upwards = (std::abs(dir.Y) > 0.7f);
		float ts, tc;
		// Into smoke that hangs there it turns less, so it doesn't leave the cloud
		sincosApprox((upwards ? _random.FastFloat(-0.08f, 0.08f) : _random.FastFloat(-0.4f, 0.4f)) * (1.0f - 0.4f * crowd), ts, tc);
		const Vector2f smokeDir = Vector2f(dir.X * tc - dir.Y * ts, dir.Y * tc + dir.X * ts);

		// The blast shoves that smoke forward, rolls it up at the sides and blows it apart, see GetWind()
		if ((std::int32_t)_gusts.size() >= MaxGusts) {
			std::size_t oldest = 0;
			for (std::size_t i = 1; i < _gusts.size(); i++) {
				if (_gusts[i].Age > _gusts[oldest].Age) {
					oldest = i;
				}
			}
			_gusts[oldest] = _gusts.back();
			_gusts.pop_back();
		}
		Gust& gust = _gusts.emplace_back();
		gust.Pos = blastPos;
		gust.Dir = smokeDir;
		gust.Strength = (e.Kind == EffectKind::MuzzleFlash ? 1.5f : 1.0f) * scale * _random.FastFloat(0.85f, 1.15f);
		gust.Swirl = (upwards ? _random.FastFloat(-0.05f, 0.05f) : side * _random.FastFloat(-0.08f, 0.03f));
		gust.Burst = 1.8f * scale;
		gust.Radius = 14.0f * scale;
		gust.Age = 0.0f;
		gust.Emitter = emitter;

		// From the frame of the gun (forward, down) to the world, mirrored when it points left
		auto toWorld = [&](float forward, float down) {
			return Vector2f(smokeDir.X * forward - smokeDir.Y * down * side, smokeDir.Y * forward + smokeDir.X * down * side);
		};
		auto addPuff = [&](Vector2f offset, Vector2f speed, float size, float sizeEnd, float life, float alpha, float drag, float rise,
				float curl, float delay, bool warm) {
			// Where the wisp is in the chain, the first ones still leave from the muzzle
			const float along = std::min(delay / 0.33f, 1.0f);
			const Vector2f wander = Vector2f(std::sin(wanderPhase[0] + along * wanderRate[0]), std::sin(wanderPhase[1] + along * wanderRate[1])) *
				(5.0f * move * scale * std::min(along * 2.0f, 1.0f));
			if (Particle* p = AddParticle(ParticleKind::Puff, e.Pos + toWorld(offset.X, offset.Y) + wander, toWorld(speed.X, speed.Y) / 60.0f,
					life * 60.0f, EffectLook::Smoke, (std::uint16_t)(e.Depth - 1))) {
				p->Emitter = emitter;
				p->Age = -delay * 60.0f;
				// Spread out, the wisps are larger and hazy, so they still reach each other
				p->Size = size * PuffScale * scale * (1.0f + 0.8f * loose);
				p->SizeEnd = sizeEnd * PuffScale * scale * (1.0f + 0.4f * fall) * (1.0f + 0.25f * loose);
				p->Timer = loose;
				p->Drag = drag / 60.0f;
				p->Gravity = -rise / 3600.0f;
				p->Curl = curl * side / 60.0f;
				p->Alpha = alpha * thin;
				p->Speed += Vector2f(std::sin(wanderPhase[2] + along * wanderRate[2]), std::sin(wanderPhase[3] + along * wanderRate[3])) * (0.25f * loose);
				if (fall > 0.0f) {
					p->Speed += Vector2f(_random.FastFloat(-1.0f, 1.0f), _random.FastFloat(-1.2f, 0.4f)) * (0.7f * fall);
				}
				p->Shade = 1;
				p->Flags = (warm ? FlagWarm : 0);
			}
		};

		// Into smoke that is already there goes less new one, the shot feeds the cloud instead of covering it
		std::int32_t wispCount = ScaleCount(14);
		wispCount -= (std::int32_t)(std::max(0.4f * crowd, 0.2f * move) * (float)wispCount);

		if (upwards) {
			// It rises slower and spreads evenly to both sides into a wider cloud, the wisps take turns at the sides
			std::int32_t gasCount = ScaleCount(3);
			for (std::int32_t i = 0; i < gasCount; i++) {
				addPuff(Vector2f(0.0f, 0.0f), Vector2f(_random.FastFloat(35.0f, 55.0f) * reach, _random.FastFloat(-15.0f, 15.0f)), 1.6f,
					_random.FastFloat(5.0f, 6.5f), _random.FastFloat(0.8f, 1.05f), 0.55f, 3.5f, 6.0f * riseScale, 0.0f, (float)i * 0.012f, true);
			}
			for (std::int32_t i = 0; i < wispCount; i++) {
				const float k = (float)i / (float)std::max<std::int32_t>(wispCount - 1, 1);
				const float sideSign = ((i & 1) != 0 ? 1.0f : -1.0f);
				addPuff(Vector2f(-1.0f, 0.0f), Vector2f((50.0f - 30.0f * k + _random.FastFloat(-5.0f, 5.0f)) * reach, sideSign * (8.0f + 30.0f * k) * _random.FastFloat(0.85f, 1.15f)),
					1.6f, (4.2f + 3.0f * k) * _random.FastFloat(0.9f, 1.2f), 1.15f + 0.3f * k, 0.6f, 2.2f, 4.0f * riseScale,
					sideSign * 0.8f * curlScale, 0.02f + (float)i * 0.022f * (14.0f / (float)wispCount), true);
			}
			return;
		}

		std::int32_t gasCount = ScaleCount(3);
		for (std::int32_t i = 0; i < gasCount; i++) {
			addPuff(Vector2f(0.0f, 0.0f), Vector2f(_random.FastFloat(70.0f, 120.0f) * reach, _random.FastFloat(-12.0f, 6.0f)), 1.6f,
				_random.FastFloat(4.5f, 6.0f), _random.FastFloat(0.8f, 1.05f), 0.55f, 3.5f, 10.0f * riseScale, 0.0f, (float)i * 0.012f, true);
		}
		for (std::int32_t i = 0; i < wispCount; i++) {
			const float k = (float)i / (float)std::max<std::int32_t>(wispCount - 1, 1);
			// Less spread between the wisps than in the recipe, so they keep together as one cloud
			addPuff(Vector2f(-1.0f, 0.0f), Vector2f((115.0f - 75.0f * k + _random.FastFloat(-7.0f, 7.0f)) * reach, -6.0f - 10.0f * k + _random.FastFloat(-3.0f, 3.0f)),
				1.4f, (3.6f + 2.6f * k) * _random.FastFloat(0.9f, 1.2f), 1.15f + 0.3f * k, 0.62f, 2.2f, 6.0f * riseScale,
				(-4.4f + 1.8f * k) * curlScale + _random.FastFloat(-0.25f, 0.25f), 0.02f + (float)i * 0.022f * (14.0f / (float)wispCount), true);
		}
		if (ScaleCount(1) > 0) {
			addPuff(Vector2f(-10.0f, -2.0f), Vector2f(-6.0f, -18.0f), 1.2f, 4.0f, 1.05f, 0.4f, 2.5f, 8.0f, 0.0f, 0.03f, false);
		}
	}

	void EffectSystem::SpawnFlash(const EffectEvent& e, Vector2f dir)
	{
		const float scale = e.Scale;

		Flash& f = _flashes.emplace_back();
		f.Pos = e.Pos;
		f.Dir = dir;
		f.Age = 0.0f;
		f.Scale = scale;
		f.Depth = e.Depth;
		f.Look = e.Look;
		f.Anchored = false;
		f.Offset = Vector2f::Zero;
		if (e.Anchor != nullptr) {
			f.Anchor = e.Anchor->shared_from_this();
			f.Offset = e.Pos - GetDrawnPos(e.Anchor);
			f.Anchored = true;
		}

		// A fat fireball at the muzzle, a spike forward and a burst of rays round it, longest forward, shortest blown
		// back, each side on its own, so every shot is a different spiky star
		struct Lobe {
			float Offset, Length, HalfWidth, Core, Cos, Sin;
			bool Back;
		};
		Lobe lobes[MaxLobes];
		std::int32_t count = 0;
		auto addLobe = [&](float offset, float angle, float length, float halfWidth, float core, bool back) {
			Lobe& l = lobes[count++];
			l.Offset = offset;
			l.Length = length * scale;
			l.HalfWidth = halfWidth * scale;
			l.Core = core;
			l.Back = back;
			sincosApprox(angle, l.Sin, l.Cos);
		};
		addLobe(0.5f, _random.FastFloat(-0.08f, 0.08f), _random.FastFloat(5.5f, 8.0f), _random.FastFloat(2.1f, 2.6f), 0.35f, false);
		addLobe(2.0f, _random.FastFloat(-0.07f, 0.07f), _random.FastFloat(15.0f, 22.0f), _random.FastFloat(1.0f, 1.3f), 0.245f, false);
		for (float side : { -1.0f, 1.0f }) {
			if (_random.FastFloat() < 0.85f) {
				addLobe(_random.FastFloat(0.5f, 2.0f), side * _random.FastFloat(0.3f, 0.8f), _random.FastFloat(7.0f, 12.0f), _random.FastFloat(1.1f, 1.5f), 0.175f, false);
			}
			if (_random.FastFloat() < 0.6f) {
				addLobe(_random.FastFloat(0.5f, 2.0f), side * _random.FastFloat(1.15f, 1.7f), _random.FastFloat(4.5f, 8.0f), _random.FastFloat(1.0f, 1.3f), 0.175f, false);
			}
			if (_random.FastFloat() < 0.7f) {
				addLobe(_random.FastFloat(0.5f, 2.0f), side * _random.FastFloat(2.0f, 2.7f), _random.FastFloat(3.0f, 5.5f), 1.0f, 0.175f, true);
			}
		}

		// Both frames pixel by pixel, the second one the same shape cooled, shorter and thinner and without the back
		// rays: a white core, a hot inner flame, a body and a ragged rim, by how deep a pixel sits inside its lobe
		float c, s;
		sincosApprox(atan2Approx(dir.Y, dir.X) + _random.FastFloat(-0.05f, 0.05f), s, c);
		const std::uint32_t seed = _random.Next();
		for (std::int32_t frame = 0; frame < 2; frame++) {
			const float lengthScale = (frame == 0 ? 1.0f : 0.6f), widthScale = (frame == 0 ? 1.0f : 0.72f);
			float reach = 2.0f;
			for (std::int32_t i = 0; i < count; i++) {
				reach = std::max(reach, lobes[i].Offset + lobes[i].Length * lengthScale + 2.0f);
			}
			const std::int32_t extent = (std::int32_t)std::ceil(reach);
			const float noiseScale = 0.5f * std::min(1.0f, reach / 14.0f);

			SmallVector<FlashRun, 0>& runs = f.Runs[frame];
			for (std::int32_t y = -extent; y < extent; y++) {
				std::int32_t lastBand = -1;
				for (std::int32_t x = -extent; x < extent; x++) {
					const float dx = (float)x + 0.5f, dy = (float)y + 0.5f;
					const float along = dx * c + dy * s, across = -dx * s + dy * c;
					float m = -9.0f;
					bool hot = false, warm = false;
					for (std::int32_t i = 0; i < count; i++) {
						const Lobe& l = lobes[i];
						if (l.Back && frame != 0) {
							continue;
						}
						const float length = l.Length * lengthScale, halfWidth = l.HalfWidth * widthScale;
						const float lu = (along - l.Offset) * l.Cos + across * l.Sin;
						const float lv = std::abs(-(along - l.Offset) * l.Sin + across * l.Cos);
						// Too far to show even with the ragged rim
						if (lu < -1.5f || lu > length + 1.0f || lv > halfWidth + 1.2f) {
							continue;
						}
						const float k = std::max(lu, 0.0f) / length;
						const float r = halfWidth * std::pow(std::max(0.0f, 1.0f - k), 0.8f) * std::min(1.0f, 0.45f + k * 3.0f);
						const float depth = r - lv;
						m = std::max(m, depth);
						if (lu < length * l.Core && lv <= r * 0.5f) {
							hot = true;
						}
						if (depth > r * 0.4f) {
							warm = true;
						}
					}
					const float around = 1.6f - std::sqrt((along - 0.5f) * (along - 0.5f) + across * across);
					m = std::max(m, around);
					if (around > 0.6f) {
						hot = true;
					}
					m += ((float)(Hash((std::uint32_t)(x * 73 + y * 151), seed + (std::uint32_t)frame) & 0xFFFFu) / 65535.0f - 0.5f) * noiseScale;

					const std::int32_t band = (m < -0.85f ? -1 : (m < 0.0f ? 3 : (hot ? 0 : (warm ? 1 : 2))));
					if (band >= 0 && band == lastBand && runs.back().Length < UINT8_MAX) {
						runs.back().Length++;
					} else if (band >= 0) {
						runs.push_back({ (std::int8_t)x, (std::int8_t)y, 1, (std::uint8_t)band });
					}
					lastBand = band;
				}
			}
		}
	}

	bool EffectSystem::SpawnZapDeath(const Resources::GenericGraphicResource* base, std::int32_t paletteOffset, std::int32_t frame, Vector2f topLeft, bool facingLeft,
		std::uint16_t depth)
	{
#if defined(TILEMAP_USE_SINGLE_DRAW)
		// The body is drawn from the texels of the sprite, it's left to the debris where they can't be drawn
		if (base == nullptr || PreferencesCache::Particles == ParticleQuality::Off) {
			return false;
		}
		const Texture* texture = base->TextureDiffuse.get();
		const bool indexed = ((base->Flags & Resources::GenericGraphicResourceFlags::Indexed) == Resources::GenericGraphicResourceFlags::Indexed);
		if (base->Mask == nullptr || texture == nullptr ||
			ContentResolver::Get().GetShader(indexed ? PrecompiledShader::TileMapMeshPalette : PrecompiledShader::TileMapMesh) == nullptr) {
			return false;
		}

		const Recti rect = base->GetFrameRect(frame);
		const Vector2i offset = base->GetFrameOffset(frame);
		const Vector2i texSize = texture->GetSize();
		const std::int32_t stride = base->GetMaskStride();
		const std::uint8_t* mask = base->Mask.get();
		if (rect.W <= 0 || rect.H <= 0 || texSize.X <= 0 || texSize.Y <= 0) {
			return false;
		}

		// Pixel by pixel up to the budget, a big body burns in coarser blocks
#if defined(RHI_LOW_POWER_GPU)
		constexpr std::int32_t MaxBodyPixels = 1024;
#else
		constexpr std::int32_t MaxBodyPixels = 2304;
#endif
		std::int32_t step = std::max<std::int32_t>((std::int32_t)std::ceil(std::sqrt((float)(rect.W * rect.H) / (float)MaxBodyPixels)), 1);
		if (PreferencesCache::Particles == ParticleQuality::Low) {
			step *= 2;
		}
		step = std::min<std::int32_t>(step, 64);

		auto isSolid = [&](std::int32_t fx, std::int32_t fy) {
			if (fx < 0 || fy < 0 || fx >= rect.W || fy >= rect.H) {
				return false;
			}
			const std::int32_t w = std::min(step, rect.W - fx), h = std::min(step, rect.H - fy);
			for (std::int32_t y = 0; y < h; y++) {
				const std::int32_t row = (rect.Y + fy + y) * stride + rect.X + fx;
				for (std::int32_t x = 0; x < w; x++) {
					if (Resources::IsMaskPixelSolid(mask, row + x)) {
						return true;
					}
				}
			}
			return false;
		};

		auto body = std::make_unique<Body>();
		body->MinX = INT32_MAX;
		body->MinY = INT32_MAX;
		body->MaxX = INT32_MIN;
		body->MaxY = INT32_MIN;
		for (std::int32_t fy = 0; fy < rect.H; fy += step) {
			for (std::int32_t fx = 0; fx < rect.W; fx += step) {
				if (!isSolid(fx, fy)) {
					continue;
				}
				const std::int32_t w = std::min(step, rect.W - fx), h = std::min(step, rect.H - fy);
				BodyPixel& pixel = body->Pixels.emplace_back();
				// Mirrored around the hotspot, as the sprite is drawn
				pixel.X = (std::int16_t)(facingLeft ? 2 * base->Hotspot.X - offset.X - fx - w : offset.X + fx);
				pixel.Y = (std::int16_t)(offset.Y + fy);
				pixel.TexX = (std::int16_t)(rect.X + fx);
				pixel.TexY = (std::int16_t)(rect.Y + fy);
				pixel.W = (std::uint8_t)w;
				pixel.H = (std::uint8_t)h;
				pixel.Edge = (!isSolid(fx - step, fy) || !isSolid(fx + step, fy) || !isSolid(fx, fy - step) || !isSolid(fx, fy + step));
				// The outline catches fire a moment sooner
				pixel.Key = (pixel.Edge ? -0.02f : 0.0f);
				body->MinX = std::min<std::int32_t>(body->MinX, pixel.X);
				body->MinY = std::min<std::int32_t>(body->MinY, pixel.Y);
				body->MaxX = std::max<std::int32_t>(body->MaxX, pixel.X + w);
				body->MaxY = std::max<std::int32_t>(body->MaxY, pixel.Y + h);
			}
		}
		if (body->Pixels.empty()) {
			return false;
		}

		const std::int32_t rows = body->MaxY - body->MinY;
		body->RowMinX.assign(rows, INT16_MAX);
		body->RowMaxX.assign(rows, INT16_MIN);
		const float height = (float)std::max<std::int32_t>(rows, 1);
		const float noisePhase = _random.FastFloat(0.0f, 64.0f);
		Vector2f sum = Vector2f::Zero;
		for (BodyPixel& pixel : body->Pixels) {
			// The seam climbs from the feet, wavy and ragged
			float u = (float)(body->MaxY - (pixel.Y + pixel.H)) / height;
			float t = (float)pixel.X * 0.35f + noisePhase;
			float cell = std::floor(t);
			float f = t - cell;
			f = f * f * (3.0f - 2.0f * f);
			float n0 = (float)(Hash((std::uint32_t)cell, 0xB0D1u) & 0xFFFFu) / 65535.0f;
			float n1 = (float)(Hash((std::uint32_t)cell + 1u, 0xB0D1u) & 0xFFFFu) / 65535.0f;
			pixel.Key += u + 0.08f * (_random.FastFloat() - 0.5f) + 0.06f * (n0 + (n1 - n0) * f - 0.5f);

			for (std::int32_t y = pixel.Y; y < pixel.Y + pixel.H; y++) {
				std::int32_t row = y - body->MinY;
				body->RowMinX[row] = std::min<std::int16_t>(body->RowMinX[row], pixel.X);
				body->RowMaxX[row] = std::max<std::int16_t>(body->RowMaxX[row], (std::int16_t)(pixel.X + pixel.W));
			}
			sum += Vector2f((float)pixel.X + (float)pixel.W * 0.5f, (float)pixel.Y + (float)pixel.H * 0.5f);
		}
		std::sort(body->Pixels.begin(), body->Pixels.end(), [](const BodyPixel& a, const BodyPixel& b) {
			return (a.Key < b.Key);
		});

		body->SpriteTexture = texture;
		body->InvTextureSize = Vector2f(1.0f / (float)texSize.X, 1.0f / (float)texSize.Y);
		// Whole pixels, so every block covers its texels exactly
		body->Origin = Vector2f(std::floor(topLeft.X), std::floor(topLeft.Y));
		body->Center = body->Origin + sum / (float)body->Pixels.size();
		body->Age = 0.0f;
		body->Front = BurnStart;
		body->PaletteOffset = (indexed ? paletteOffset : -1);
		body->Step = step;
		body->ReleasedCount = 0;
		body->Depth = depth;
		body->FlipX = facingLeft;
		for (std::int32_t i = 0; i < BodyTongues; i++) {
			body->TongueOffset[i] = _random.FastFloat(0.2f, 0.8f);
			body->TongueHeight[i] = _random.FastFloat(6.0f, 12.0f);
			body->TongueSeed[i] = _random.FastFloat(0.0f, fTwoPi);
		}

		// The lower half is gone with the strike, only ash, embers and smoke are left of it
		const std::int32_t total = (std::int32_t)body->Pixels.size();
		while (body->ReleasedCount < total && body->Pixels[body->ReleasedCount].Key < BurnStart) {
			ReleaseBodyPixel(*body, body->Pixels[body->ReleasedCount], true);
			body->ReleasedCount++;
		}
		const float burntY = GetSeamY(*body);
		std::int32_t smokeCount = ScaleCount(2);
		for (std::int32_t i = 0; i < smokeCount; i++) {
			SpawnSmoke(body->Origin + Vector2f(_random.FastFloat((float)body->MinX, (float)body->MaxX), _random.FastFloat(burntY, (float)body->MaxY)),
				(std::uint16_t)(depth + 1));
		}

		// The bolt sets the rest alight
		const Vector2f seamCenter = body->Origin + Vector2f((float)(body->MinX + body->MaxX) * 0.5f, burntY);
		SpawnSparks(seamCenter, -fPiOver2, fPi, 10, 60.0f, 180.0f, 0.2f, 0.45f, EffectLook::Fire, (std::uint16_t)(depth + 2));
		AddPulse(seamCenter, IgniteFrames + 6.0f, 1.0f, 0.8f, 80.0f);

		_bodies.push_back(Death::move(body));
		return true;
#else
		return false;
#endif
	}

	void EffectSystem::UpdateBodies(float timeMult)
	{
		const float rate = (ScaleCount(2) < 2 ? 0.5f : 1.0f);

		for (std::size_t i = 0; i < _bodies.size();) {
			Body& b = *_bodies[i];
			b.Age += timeMult;
			// Moving at once and slowing down towards the top
			const float t = std::clamp((b.Age - IgniteFrames) / BurnFrames, 0.0f, 1.0f);
			b.Front = BurnStart + (1.06f - BurnStart) * std::sin(t * fPiOver2);

			// Everything is gone once the seam reaches the top, even what the noise put above it
			const std::int32_t total = (std::int32_t)b.Pixels.size();
			while (b.ReleasedCount < total && (t >= 1.0f || b.Pixels[b.ReleasedCount].Key < b.Front)) {
				ReleaseBodyPixel(b, b.Pixels[b.ReleasedCount], false);
				b.ReleasedCount++;
			}
			if (t >= 1.0f) {
				_bodies.erase(_bodies.begin() + i);
				continue;
			}

			// Flames, smoke and embers keep coming off the seam
			const float strength = GetSeamStrength(b);
			const float seamY = GetSeamY(b);
			const std::int32_t row = std::clamp<std::int32_t>((std::int32_t)seamY - b.MinY, 0, (std::int32_t)b.RowMinX.size() - 1);
			const std::int32_t x0 = b.RowMinX[row], x1 = b.RowMaxX[row];
			if (strength > 0.05f && x0 < x1) {
				auto at = [&]() {
					return b.Origin + Vector2f(_random.FastFloat((float)x0, (float)x1), seamY);
				};
				const float chance = strength * rate * timeMult;
				if (_random.FastFloat() < 0.5f * chance) {
					SpawnFlame(at(), (std::uint16_t)(b.Depth + 2));
				}
				if (_random.FastFloat() < 0.34f * chance) {
					SpawnSmoke(at(), (std::uint16_t)(b.Depth + 1));
				}
				if (_random.FastFloat() < 0.15f * chance) {
					SpawnEmber(at(), (std::uint16_t)(b.Depth + 2));
				}
			}
			i++;
		}
	}

	void EffectSystem::ReleaseBodyPixel(Body& body, const BodyPixel& pixel, bool alreadyBurnt)
	{
		// Fewer pixels leave something behind on low quality
		if (ScaleCount(2) < 2 && _random.NextBool()) {
			return;
		}

		const Vector2f at = body.Origin + Vector2f((float)pixel.X + (float)pixel.W * 0.5f, (float)pixel.Y + (float)pixel.H * 0.5f);
		const float roll = _random.FastFloat();
		if (roll < 0.2f) {
			// Ash, grit from the feet falls and bounces, flakes from higher up drift down slowly
			const bool grit = ((float)(body.MaxY - pixel.Y) < (float)(body.MaxY - body.MinY) * 0.25f);
			const Vector2f speed = (grit ? Vector2f(_random.FastFloat(-25.0f, 25.0f), -_random.FastFloat(10.0f, 40.0f))
				: Vector2f(_random.FastFloat(-10.0f, 10.0f), _random.FastFloat(-8.0f, 2.0f))) / 60.0f;
			const float life = (grit ? _random.FastFloat(0.6f, 1.0f) : _random.FastFloat(0.9f, 1.6f)) * 60.0f;
			if (Particle* p = AddParticle(ParticleKind::Chip, at, speed, life, EffectLook::Smoke, body.Depth)) {
				p->Gravity = (grit ? Gravity : 35.0f / 3600.0f);
				p->Drag = (grit ? 0.8f : 2.2f) / 60.0f;
				p->Flags = (grit ? FlagBounce : 0);
				p->Shade = (std::uint8_t)_random.Fast(5, 8);
				p->Size = (float)std::min<std::int32_t>(body.Step, 2);
			}
		} else if (roll < 0.32f) {
			SpawnEmber(at, (std::uint16_t)(body.Depth + 2));
		} else if (!alreadyBurnt) {
			// What burnt before the seam showed up isn't burning anymore
			if (roll < 0.4f) {
				SpawnFlame(at, (std::uint16_t)(body.Depth + 2));
			} else if (roll < 0.44f) {
				SpawnSmoke(at, (std::uint16_t)(body.Depth + 1));
			}
		}
	}

	void EffectSystem::SpawnFlame(Vector2f pos, std::uint16_t depth)
	{
		Vector2f speed = Vector2f(_random.FastFloat(-12.0f, 12.0f), -_random.FastFloat(10.0f, 35.0f)) / 60.0f;
		if (Particle* p = AddParticle(ParticleKind::Flame, pos, speed, _random.FastFloat(0.35f, 0.6f) * 60.0f, EffectLook::Fire, depth)) {
			p->Gravity = -95.0f / 3600.0f;
			p->Drag = 4.0f / 60.0f;
			p->Size = _random.FastFloat(2.0f, 3.2f);
			p->SizeEnd = 0.6f;
			p->Shade = 1;
			p->Flags = (_random.FastFloat() < 0.35f ? FlagSmokes : 0);
		}
	}

	void EffectSystem::SpawnEmber(Vector2f pos, std::uint16_t depth)
	{
		Vector2f speed = Vector2f(_random.FastFloat(-15.0f, 15.0f), -_random.FastFloat(10.0f, 40.0f)) / 60.0f;
		if (Particle* p = AddParticle(ParticleKind::Mote, pos, speed, _random.FastFloat(0.5f, 1.1f) * 60.0f, EffectLook::Fire, depth)) {
			p->Gravity = -30.0f / 3600.0f;
			p->Drag = 1.6f / 60.0f;
			p->Flags = FlagAdditive | FlagBlink;
			p->Shade = (std::uint8_t)_random.Fast(1, 3);
		}
	}

	void EffectSystem::SpawnSmoke(Vector2f pos, std::uint16_t depth)
	{
		Vector2f speed = Vector2f(_random.FastFloat(-6.0f, 6.0f), -_random.FastFloat(12.0f, 25.0f)) / 60.0f;
		if (Particle* p = AddParticle(ParticleKind::Puff, pos, speed, _random.FastFloat(1.0f, 1.6f) * 60.0f, EffectLook::Smoke, depth)) {
			p->Size = 2.5f;
			p->SizeEnd = _random.FastFloat(7.0f, 11.0f);
			p->Drag = 1.5f / 60.0f;
			p->Gravity = -12.0f / 3600.0f;
			p->Alpha = 0.34f;
			p->Shade = 2;
			p->Flags = FlagWarm;
		}
	}

	float EffectSystem::GetSeamStrength(const Body& body)
	{
		return std::clamp(body.Age / IgniteFrames, 0.0f, 1.0f) * std::clamp((1.06f - body.Front) * 8.0f, 0.0f, 1.0f);
	}

	float EffectSystem::GetSeamY(const Body& body)
	{
		return (float)body.MaxY - std::clamp(body.Front, 0.0f, 1.0f) * (float)(body.MaxY - body.MinY);
	}
}
