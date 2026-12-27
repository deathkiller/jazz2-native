#include "EffectSystem.h"
#include "../ContentResolver.h"
#include "../ILevelHandler.h"
#include "../PreferencesCache.h"
#include "../Actors/ActorBase.h"
#include "../Actors/Player.h"
#include "../Compatibility/JJ2Anims.Palettes.h"
#include "../Tiles/TileMap.h"

#include "../../nCine/tracy.h"
#include "../../nCine/CommonConstants.h"
#include "../../nCine/Base/Algorithms.h"
#include "../../nCine/Graphics/RenderResources.h"
#include "../../nCine/Graphics/Viewport.h"

#include <algorithm>
#include <cmath>

namespace Jazz2::Effects
{
	namespace
	{
		// The same interleaved format as the tile-layer and lighting meshes: position.xy, shape.xy, color.rgba
		constexpr std::uint32_t FloatsPerVertex = 8;
		constexpr std::uint32_t FloatsPerQuad = RenderResources::VerticesPerQuad * FloatsPerVertex;

		// Gradients of the sprite palette, brightest first; tilesets keep these ranges for the sprites
		constexpr std::uint8_t LookRamps[(std::int32_t)EffectLook::Count][LookRampSize] = {
			{ 15, 40, 41, 42, 43, 44, 45, 46 },		// Fire
			{ 15, 64, 40, 41, 42, 43, 44, 45 },		// FireUpgraded
			{ 15, 32, 33, 34, 35, 36, 37, 38 },		// Volt
			{ 72, 32, 33, 33, 34, 34, 35, 35 },		// Frost
			{ 64, 65, 66, 67, 68, 69, 70, 71 },		// Smoke
			{ 72, 73, 74, 75, 76, 77, 78, 79 },		// Steel
			{ 15, 88, 89, 90, 91, 92, 93, 94 },		// Violet
			{ 68, 69, 77, 70, 78, 71, 79, 79 },		// Charcoal
			{ 15, 15, 17, 18, 19, 20, 21, 22 },		// Plasma
			{ 64, 65, 66, 67, 68, 69, 70, 71 },		// Dust
			{ 40, 41, 43, 24, 25, 27, 29, 30 }		// Crimson
		};
		// Second gradient a look is averaged with, 0 for none - the warm and the cold grays give a neutral one, the
		// yellow and the sea greens the pure green of the lightning shield
		constexpr std::uint8_t LookRampMix[(std::int32_t)EffectLook::Count][LookRampSize] = {
			{ }, { }, { }, { },
			{ 72, 73, 74, 75, 76, 77, 78, 79 },		// Smoke
			{ }, { }, { },
			{ 0, 81, 81, 82, 83, 84, 85, 86 },		// Plasma
			{ }, { }
		};

		// 4x4 ordered thresholds, a pixel fading out to a lower alpha is drawn only above the threshold of its cell
		constexpr float BayerThresholds[16] = {
			0.5f / 16.0f, 8.5f / 16.0f, 2.5f / 16.0f, 10.5f / 16.0f, 12.5f / 16.0f, 4.5f / 16.0f, 14.5f / 16.0f, 6.5f / 16.0f,
			3.5f / 16.0f, 11.5f / 16.0f, 1.5f / 16.0f, 9.5f / 16.0f, 15.5f / 16.0f, 7.5f / 16.0f, 13.5f / 16.0f, 5.5f / 16.0f
		};

		float Luminance(const Colorf& c)
		{
			return 0.299f * c.R + 0.587f * c.G + 0.114f * c.B;
		}

		void PutQuad(SmallVector<float, 0>& v, Vector2f p0, Vector2f p1, Vector2f p2, Vector2f p3,
			Vector2f s0, Vector2f s1, Vector2f s2, Vector2f s3, const Colorf& c)
		{
			std::size_t base = v.size();
			v.resize_for_overwrite(base + FloatsPerQuad);
			float* o = v.data() + base;
			auto put = [&](Vector2f p, Vector2f s) {
				*o++ = p.X; *o++ = p.Y; *o++ = s.X; *o++ = s.Y;
				*o++ = c.R; *o++ = c.G; *o++ = c.B; *o++ = c.A;
			};
			put(p0, s0);
			put(p1, s1);
			put(p2, s2);
			put(p3, s3);
		}

		void PutRect(SmallVector<float, 0>& v, float x, float y, float w, float h, const Colorf& c)
		{
			const Vector2f z = Vector2f::Zero;
			PutQuad(v, Vector2f(x, y), Vector2f(x + w, y), Vector2f(x + w, y + h), Vector2f(x, y + h), z, z, z, z, c);
		}

		void PutTaper(SmallVector<float, 0>& v, Vector2f a, Vector2f b, float widthA, float widthB, const Colorf& c)
		{
			Vector2f d = b - a;
			float length = d.Length();
			if (length < 0.01f) {
				PutRect(v, a.X - widthA * 0.5f, a.Y - widthA * 0.5f, widthA, widthA, c);
				return;
			}
			Vector2f n = Vector2f(-d.Y, d.X) / length;
			Vector2f na = n * (widthA * 0.5f), nb = n * (widthB * 0.5f);
			const Vector2f z = Vector2f::Zero;
			PutQuad(v, a + na, b + nb, b - nb, a - na, z, z, z, z, c);
		}

		void PutLine(SmallVector<float, 0>& v, Vector2f a, Vector2f b, float width, const Colorf& c)
		{
			PutTaper(v, a, b, width, width, c);
		}

		void PutDisc(SmallVector<float, 0>& v, Vector2f center, float radius, const Colorf& c)
		{
			PutQuad(v, Vector2f(center.X - radius, center.Y - radius), Vector2f(center.X + radius, center.Y - radius),
				Vector2f(center.X + radius, center.Y + radius), Vector2f(center.X - radius, center.Y + radius),
				Vector2f(-1.0f, -1.0f), Vector2f(1.0f, -1.0f), Vector2f(1.0f, 1.0f), Vector2f(-1.0f, 1.0f), c);
		}

		// A soft disc drawn out along a direction
		void PutStretchedDisc(SmallVector<float, 0>& v, Vector2f center, Vector2f dir, float length, float radius, const Colorf& c)
		{
			const Vector2f a = dir * length, n = Vector2f(-dir.Y, dir.X) * radius;
			PutQuad(v, center - a - n, center + a - n, center + a + n, center - a + n,
				Vector2f(-1.0f, -1.0f), Vector2f(1.0f, -1.0f), Vector2f(1.0f, 1.0f), Vector2f(-1.0f, 1.0f), c);
		}

		// Solid round-ish blob of pixels, a soft disc would blur a shape that should stay crisp
		void PutBlob(SmallVector<float, 0>& v, Vector2f center, float radius, const Colorf& c)
		{
			float inner = radius * 0.6f;
			PutRect(v, std::floor(center.X - radius), std::floor(center.Y - inner), std::ceil(radius * 2.0f), std::ceil(inner * 2.0f), c);
			PutRect(v, std::floor(center.X - inner), std::floor(center.Y - radius), std::ceil(inner * 2.0f), std::ceil(radius * 2.0f), c);
		}

		// A disc of whole pixels, one run per row
		void PutSolidDisc(SmallVector<float, 0>& v, Vector2f center, float radius, const Colorf& c)
		{
			if (radius < 0.6f) {
				PutRect(v, std::floor(center.X), std::floor(center.Y), 1.0f, 1.0f, c);
				return;
			}
			const float r2 = radius * radius;
			for (std::int32_t y = (std::int32_t)std::floor(center.Y - radius); y <= (std::int32_t)std::ceil(center.Y + radius); y++) {
				const float dy = (float)y + 0.5f - center.Y, s2 = r2 - dy * dy;
				if (s2 < 0.0f) {
					continue;
				}
				const float s = std::sqrt(s2);
				const float x0 = std::ceil(center.X - s - 0.5f), x1 = std::floor(center.X + s - 0.5f);
				if (x1 >= x0) {
					PutRect(v, x0, (float)y, x1 - x0 + 1.0f, 1.0f, c);
				}
			}
		}

		// A line of whole pixels, one step at a time
		void PutPixelLine(SmallVector<float, 0>& v, Vector2f a, Vector2f b, const Colorf& c)
		{
			std::int32_t x0 = (std::int32_t)std::floor(a.X), y0 = (std::int32_t)std::floor(a.Y);
			const std::int32_t x1 = (std::int32_t)std::floor(b.X), y1 = (std::int32_t)std::floor(b.Y);
			const std::int32_t dx = std::abs(x1 - x0), dy = -std::abs(y1 - y0);
			const std::int32_t stepX = (x0 < x1 ? 1 : -1), stepY = (y0 < y1 ? 1 : -1);
			std::int32_t error = dx + dy;
			for (std::int32_t i = 0; i < 64; i++) {
				PutRect(v, (float)x0, (float)y0, 1.0f, 1.0f, c);
				if (x0 == x1 && y0 == y1) {
					break;
				}
				const std::int32_t e2 = 2 * error;
				if (e2 >= dy) {
					error += dy;
					x0 += stepX;
				}
				if (e2 <= dx) {
					error += dx;
					y0 += stepY;
				}
			}
		}

		void PutGlowLine(SmallVector<float, 0>& v, Vector2f a, Vector2f b, float width, const Colorf& c)
		{
			Vector2f d = b - a;
			float length = d.Length();
			if (length < 0.01f) {
				return;
			}
			Vector2f n = Vector2f(-d.Y, d.X) * (width * 0.5f / length);
			PutQuad(v, a + n, b + n, b - n, a - n, Vector2f(0.0f, 1.0f), Vector2f(0.0f, 1.0f), Vector2f(0.0f, -1.0f), Vector2f(0.0f, -1.0f), c);
		}

		Vector2f Rotate(Vector2f v, float angle)
		{
			float s, c;
			sincosApprox(angle, s, c);
			return Vector2f(v.X * c - v.Y * s, v.X * s + v.Y * c);
		}

		Colorf Mix(const Colorf& a, const Colorf& b, float t)
		{
			return Colorf(a.R + (b.R - a.R) * t, a.G + (b.G - a.G) * t, a.B + (b.B - a.B) * t, a.A);
		}

		// What the smoke takes over of the motion of a shooter, a jump lifts it only a little
		Vector2f GetCarriedSpeed(Vector2f speed)
		{
			return Vector2f(speed.X, speed.Y < 0.0f ? std::max(speed.Y * 0.3f, -1.2f) : speed.Y);
		}
	}

	EffectSystem::EffectSystem(ILevelHandler* levelHandler)
		: _levelHandler(levelHandler), _vertexBuffersUsed(0), _commandsUsed(0), _frame(0), _paletteRevision(UINT32_MAX),
			_timeMult(1.0f), _wasEnabled(false)
	{
		SetVisitOrderState(SceneNode::VisitOrderState::Disabled);
		_particles.reserve(256);
	}

	EffectSystem::~EffectSystem()
	{
	}

	bool EffectSystem::IsSupported()
	{
#if defined(RHI_CAP_SHADERS) && defined(RHI_CAP_FRAMEBUFFERS)
		auto& resolver = ContentResolver::Get();
		return (!resolver.IsHeadless() && resolver.GetShader(PrecompiledShader::EffectsMesh) != nullptr);
#else
		return false;
#endif
	}

	void EffectSystem::Clear()
	{
		_particles.clear();
		_flashes.clear();
		_stars.clear();
		_pulses.clear();
		_bodies.clear();
		_emitters.clear();
		_shooters.clear();
		_gusts.clear();
		for (auto& a : _attachments) {
			a.Active = false;
		}
	}

	EffectHandle EffectSystem::CreateTracer(Vector2f pos, EffectLook look, float length, float width, std::uint16_t depth)
	{
		EffectHandle handle = AddAttachment(AttachmentType::Tracer, pos, look, depth);
		if (Attachment* a = GetAttachment(handle)) {
			a->Length = length;
			a->Width = width;
		}
		return handle;
	}

	EffectHandle EffectSystem::CreateTrail(Vector2f pos, EffectLook look, float scale, std::uint16_t depth)
	{
		EffectHandle handle = AddAttachment(AttachmentType::Trail, pos, look, depth);
		if (Attachment* a = GetAttachment(handle)) {
			a->Width = scale;
		}
		return handle;
	}

	EffectHandle EffectSystem::CreateFlame(Vector2f pos, EffectLook look, std::uint16_t depth)
	{
		return AddAttachment(AttachmentType::Flame, pos, look, depth);
	}

	EffectHandle EffectSystem::CreatePlasma(Vector2f pos, float radius, std::uint16_t depth)
	{
		EffectHandle handle = AddAttachment(AttachmentType::Plasma, pos, EffectLook::Plasma, depth);
		if (Attachment* a = GetAttachment(handle)) {
			a->Width = radius;
		}
		return handle;
	}

	void EffectSystem::UpdateAttached(EffectHandle handle, Vector2f pos)
	{
		Attachment* a = GetAttachment(handle);
		if (a == nullptr || a->Released) {
			return;
		}
		a->LastUpdateFrame = _frame;

		if (a->Type == AttachmentType::Flame) {
			Vector2f moved = pos - a->Pos;
			// A jump of the position is no movement the drops would carry on with
			a->Velocity = (moved.SqrLength() < 32.0f * 32.0f ? moved / std::max(_timeMult, 0.05f) : Vector2f::Zero);
			a->Pos = pos;
			return;
		}

		if (a->Type == AttachmentType::Tracer || a->Type == AttachmentType::Plasma) {
			Vector2f moved = pos - a->History[0];
			if (moved.SqrLength() < 0.25f) {
				return;
			}
			a->Dir = moved.Normalized();
			a->Velocity = (moved.SqrLength() < 64.0f * 64.0f ? moved / std::max(_timeMult, 0.05f) : Vector2f::Zero);
			for (std::int32_t i = std::min(a->HistoryCount, TracerHistory - 1); i > 0; i--) {
				a->History[i] = a->History[i - 1];
			}
			a->History[0] = pos;
			a->HistoryCount = std::min(a->HistoryCount + 1, TracerHistory);
			a->Pos = pos;
		} else if (a->Type == AttachmentType::Trail) {
			Vector2f diff = pos - a->Pos;
			float distance = diff.Length();
			if (distance < 0.01f || !isFinite(distance)) {
				return;
			}
			a->Dir = diff / distance;
			a->Pos = pos;

			// Farther than anything flies in a frame, it was moved there
			constexpr float MaxTrailStep = 512.0f;
			std::int32_t quality = ScaleCount(2);
			if (quality == 0 || distance > MaxTrailStep) {
				return;
			}
			// Sparse enough that the puffs stay apart, uneven so the trail billows
			const float spacing = (quality == 1 ? 8.0f : 4.5f);
			a->Distance += distance;
			while (a->Distance >= spacing) {
				a->Distance -= spacing;
				Vector2f at = pos - a->Dir * (a->Distance + 7.0f * a->Width) +
					Vector2f(_random.FastFloat(-1.0f, 1.0f), _random.FastFloat(-1.0f, 1.0f));
				Vector2f speed = -a->Dir * (_random.FastFloat(10.0f, 30.0f) / 60.0f) +
					Vector2f(_random.FastFloat(-6.0f, 6.0f), _random.FastFloat(-9.0f, 4.0f)) / 60.0f;
				// Clears soon, several missiles at once would fill the screen with it
				if (Particle* p = AddParticle(ParticleKind::Puff, at, speed, _random.FastFloat(0.7f, 1.1f) * 60.0f, EffectLook::Smoke, (std::uint16_t)(a->Depth - 1))) {
					p->Size = 3.5f * a->Width;
					p->SizeEnd = _random.FastFloat(10.0f, 16.0f) * a->Width;
					p->Drag = 3.0f / 60.0f;
					p->Gravity = -5.0f / 3600.0f;
					p->Alpha = _random.FastFloat(0.4f, 0.55f);
					p->Shade = 1;
				}
			}
		}
	}

	void EffectSystem::SetAttachedIntensity(EffectHandle handle, float intensity)
	{
		if (Attachment* a = GetAttachment(handle)) {
			a->Intensity = std::clamp(intensity, 0.0f, 1.0f);
		}
	}

	void EffectSystem::ReleaseAttached(EffectHandle& handle)
	{
		if (Attachment* a = GetAttachment(handle)) {
			ReleaseAttachment(*a);
		}
		handle = {};
	}

	void EffectSystem::ReleaseAttachment(Attachment& a)
	{
		if (a.Released) {
			return;
		}
		a.Released = true;
		if (a.Type == AttachmentType::Tracer) {
			float total = 0.0f;
			for (std::int32_t i = 0; i + 1 < a.HistoryCount; i++) {
				total += (a.History[i] - a.History[i + 1]).Length();
			}
			a.Length = std::min(a.Length, total);
			// The tail catches up with the head in about three frames
			a.Fade = std::max(a.Length, 1.0f) / 3.0f;
		}
	}

	bool EffectSystem::IsAttached(EffectHandle handle) const
	{
		const Attachment* a = GetAttachment(handle);
		return (a != nullptr && !a->Released);
	}

	void EffectSystem::EmitLights(SmallVectorImpl<LightEmitter>& lights)
	{
		if (!PreferencesCache::VolumetricEffects) {
			return;
		}

		for (const LightPulse& p : _pulses) {
			float e = 1.0f - p.Age / p.Life;
			e *= e;
			auto& light = lights.emplace_back();
			light.Pos = p.Pos;
			light.Intensity = p.Intensity * e;
			light.Brightness = p.Brightness * e;
			light.RadiusNear = 0.0f;
			light.RadiusFar = p.Radius;
			light.RingRadius = p.RingSpeed * p.Age;
		}

		for (const Flash& f : _flashes) {
			float e = std::exp(-f.Age * 0.5f);
			auto& light = lights.emplace_back();
			light.Pos = f.Pos;
			light.Intensity = 0.9f * e;
			light.Brightness = 0.5f * e;
			light.RadiusNear = 0.0f;
			light.RadiusFar = 36.0f * f.Scale;
		}

		for (const auto& body : _bodies) {
			// The fire climbing the body
			float intensity = 0.6f * GetSeamStrength(*body);
			if (intensity <= 0.01f) {
				continue;
			}
			auto& light = lights.emplace_back();
			light.Pos = body->Origin + Vector2f((float)(body->MinX + body->MaxX) * 0.5f, GetSeamY(*body) - 4.0f);
			light.Intensity = intensity;
			light.Brightness = intensity * 0.5f;
			light.RadiusNear = 0.0f;
			light.RadiusFar = 70.0f;
		}
	}

	void EffectSystem::OnEndFrame()
	{
		_vertexBuffersUsed = 0;
		_commandsUsed = 0;
	}

	void EffectSystem::OnUpdate(float timeMult)
	{
		SceneNode::OnUpdate(timeMult);

		if (!PreferencesCache::VolumetricEffects) {
			if (_wasEnabled) {
				Clear();
				_wasEnabled = false;
			}
			return;
		}
		_wasEnabled = true;

		ZoneScopedNC("Effects", 0xE08040);

		_frame++;
		_timeMult = timeMult;
		UpdateEmitters(timeMult);
		UpdateParticles(timeMult);
		UpdateAttachments(timeMult);
		UpdateBodies(timeMult);

		for (std::size_t i = 0; i < _flashes.size();) {
			Flash& f = _flashes[i];
			f.Age += timeMult;
			if (f.Age >= FlashGlowFrames) {
				_flashes[i] = Death::move(_flashes.back());
				_flashes.pop_back();
				continue;
			}
			if (f.Anchored) {
				if (auto anchor = f.Anchor.lock()) {
					f.Pos = GetDrawnPos(anchor.get()) + f.Offset;
				} else {
					f.Anchored = false;
				}
			}
			i++;
		}

		for (std::size_t i = 0; i < _stars.size();) {
			_stars[i].Age += timeMult;
			if (_stars[i].Age >= 14.0f) {
				_stars[i] = _stars.back();
				_stars.pop_back();
				continue;
			}
			i++;
		}

		for (std::size_t i = 0; i < _pulses.size();) {
			_pulses[i].Age += timeMult;
			if (_pulses[i].Age >= _pulses[i].Life) {
				_pulses[i] = _pulses.back();
				_pulses.pop_back();
				continue;
			}
			i++;
		}
	}

	bool EffectSystem::OnDraw(RenderQueue& renderQueue)
	{
		if (!PreferencesCache::VolumetricEffects) {
			return false;
		}

		ZoneScopedNC("Effects", 0xE08040);

		RefreshLookColors();

		Rectf cullRect = RenderResources::GetCurrentViewport()->GetCullingRect();
		cullRect.X -= 48.0f;
		cullRect.Y -= 48.0f;
		cullRect.W += 96.0f;
		cullRect.H += 96.0f;

		_groups.clear();
		DrawBodies(cullRect);
		DrawAttachments(cullRect);
		DrawStars(cullRect);
		DrawFlashes(cullRect);
		DrawParticles(cullRect);
		EmitCommands(renderQueue);

		return !_groups.empty();
	}

	Vector2f EffectSystem::GetDrawnOffset(Actors::ActorBase* actor)
	{
		auto* player = runtime_cast<Actors::Player>(actor);
		return (player != nullptr ? player->GetDrawnPosOffset() : Vector2f::Zero);
	}

	Vector2f EffectSystem::GetDrawnPos(Actors::ActorBase* actor)
	{
		// Sprites are drawn at whole pixels, see ActorBase::OnDraw()
		Vector2f pos = actor->GetPos() + GetDrawnOffset(actor);
		if (!PreferencesCache::UnalignedViewport) {
			pos.X = std::floor(pos.X);
			pos.Y = std::floor(pos.Y);
		}
		return pos;
	}

	std::uint32_t EffectSystem::Hash(std::uint32_t a, std::uint32_t b)
	{
		std::uint32_t h = 0x9E3779B9u ^ a;
		h = (h ^ (h >> 16)) * 0x85EBCA6Bu;
		h ^= b + 0x7F4A7C15u + (h << 6) + (h >> 2);
		h = (h ^ (h >> 13)) * 0xC2B2AE35u;
		return h ^ (h >> 16);
	}

	void EffectSystem::RefreshLookColors()
	{
		auto& resolver = ContentResolver::Get();
		std::uint32_t revision = resolver.GetSpritePaletteRevision();
		if (revision == _paletteRevision) {
			return;
		}
		_paletteRevision = revision;

		auto palettes = resolver.GetPalettes();
		auto fromPalette = [&](std::uint8_t index) {
			std::uint32_t c = palettes[index];
			return Colorf((c & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, ((c >> 16) & 0xFF) / 255.0f, 1.0f);
		};
		auto fromSpritePalette = [](std::uint8_t index) {
			const Color& c = SpritePalette[index];
			return Colorf(c.R / 255.0f, c.G / 255.0f, c.B / 255.0f, 1.0f);
		};

		for (std::int32_t look = 0; look < (std::int32_t)EffectLook::Count; look++) {
			Colorf ramp[LookRampSize];
			bool valid = true;
			float prevLuminance = 2.0f;
			for (std::int32_t i = 0; i < LookRampSize; i++) {
				std::uint8_t index = LookRamps[look][i];
				ramp[i] = fromPalette(index);
				if (std::uint8_t mix = LookRampMix[look][i]) {
					ramp[i] = Mix(ramp[i], fromPalette(mix), 0.5f);
				}
				float luminance = Luminance(ramp[i]);
				// A gradient that doesn't get darker, or a "white" that isn't bright, was used by the tileset for something else
				if (luminance > prevLuminance + 0.04f || (index == 15 && luminance < 0.6f)) {
					valid = false;
				}
				prevLuminance = luminance;
			}
			for (std::int32_t i = 0; i < LookRampSize; i++) {
				if (valid) {
					_lookColors[look][i] = ramp[i];
				} else {
					Colorf c = fromSpritePalette(LookRamps[look][i]);
					if (std::uint8_t mix = LookRampMix[look][i]) {
						c = Mix(c, fromSpritePalette(mix), 0.5f);
					}
					_lookColors[look][i] = c;
				}
			}
		}
	}

	Colorf EffectSystem::GetLookColor(EffectLook look, std::int32_t shade, float alpha) const
	{
		const Colorf& c = _lookColors[(std::int32_t)look][std::clamp<std::int32_t>(shade, 0, LookRampSize - 1)];
		return Colorf(c.R, c.G, c.B, alpha);
	}

	Colorf EffectSystem::GetLookColorBlended(EffectLook look, float shade, float alpha) const
	{
		shade = std::clamp(shade, 0.0f, (float)(LookRampSize - 1));
		std::int32_t index = std::min((std::int32_t)shade, LookRampSize - 2);
		return Mix(GetLookColor(look, index, alpha), GetLookColor(look, index + 1, alpha), shade - (float)index);
	}

	std::int32_t EffectSystem::ScaleCount(std::int32_t count) const
	{
		switch (PreferencesCache::Particles) {
			case ParticleQuality::Off: return 0;
			case ParticleQuality::Low: return (count + 1) / 2;
			default: return count;
		}
	}

	EffectSystem::Particle* EffectSystem::AddParticle(ParticleKind kind, Vector2f pos, Vector2f speed, float life, EffectLook look, std::uint16_t depth)
	{
		if ((std::int32_t)_particles.size() >= MaxParticles) {
			return nullptr;
		}
		Particle& p = _particles.emplace_back();
		p.Pos = pos;
		p.Speed = speed;
		p.Age = 0.0f;
		p.Life = std::max(life, 1.0f);
		p.Size = 1.0f;
		p.SizeEnd = 1.0f;
		p.Drag = 0.0f;
		p.Gravity = 0.0f;
		p.Curl = 0.0f;
		p.Alpha = 1.0f;
		p.Timer = 0.0f;
		p.Depth = depth;
		p.Emitter = NoEmitter;
		p.Kind = kind;
		p.Look = look;
		p.Flags = 0;
		p.Shade = 0;
		return &p;
	}

	EffectSystem::Attachment* EffectSystem::GetAttachment(EffectHandle handle)
	{
		if (handle.Generation == 0 || handle.Index >= _attachments.size()) {
			return nullptr;
		}
		Attachment& a = _attachments[handle.Index];
		return (a.Active && a.Generation == handle.Generation ? &a : nullptr);
	}

	const EffectSystem::Attachment* EffectSystem::GetAttachment(EffectHandle handle) const
	{
		if (handle.Generation == 0 || handle.Index >= _attachments.size()) {
			return nullptr;
		}
		const Attachment& a = _attachments[handle.Index];
		return (a.Active && a.Generation == handle.Generation ? &a : nullptr);
	}

	EffectHandle EffectSystem::AddAttachment(AttachmentType type, Vector2f pos, EffectLook look, std::uint16_t depth)
	{
		std::size_t index = _attachments.size();
		for (std::size_t i = 0; i < _attachments.size(); i++) {
			if (!_attachments[i].Active) {
				index = i;
				break;
			}
		}
		if (index == _attachments.size()) {
			if (index >= UINT16_MAX) {
				return {};
			}
			_attachments.emplace_back().Generation = 0;
		}

		Attachment& a = _attachments[index];
		a.Generation++;
		if (a.Generation == 0) {
			a.Generation = 1;
		}
		a.Type = type;
		a.Look = look;
		a.Depth = depth;
		a.Active = true;
		a.Released = false;
		a.Pos = pos;
		a.Dir = Vector2f(1.0f, 0.0f);
		a.Length = 0.0f;
		a.Width = 1.0f;
		a.Age = 0.0f;
		a.Fade = 1.0f;
		a.Distance = 0.0f;
		a.Velocity = Vector2f::Zero;
		a.Intensity = 1.0f;
		a.History[0] = pos;
		a.HistoryCount = 1;
		a.LastUpdateFrame = _frame;
		return { (std::uint16_t)index, a.Generation };
	}

	void EffectSystem::AddPulse(Vector2f pos, float life, float intensity, float brightness, float radius, float ringSpeed)
	{
		LightPulse& p = _pulses.emplace_back();
		p.Pos = pos;
		p.Age = 0.0f;
		p.Life = life;
		p.Intensity = intensity;
		p.Brightness = brightness;
		p.Radius = radius;
		p.RingSpeed = ringSpeed;
	}

	std::uint16_t EffectSystem::AddEmitter(Actors::ActorBase* anchor, Vector2f pos)
	{
		if (anchor == nullptr) {
			return NoEmitter;
		}
		std::size_t index = _emitters.size();
		for (std::size_t i = 0; i < _emitters.size(); i++) {
			if (!_emitters[i].Active) {
				index = i;
				break;
			}
		}
		if (index >= NoEmitter) {
			return NoEmitter;
		}

		// One shooter for all the clouds of the same actor
		std::size_t shooterIndex = _shooters.size();
		for (std::size_t i = 0; i < _shooters.size(); i++) {
			if (!_shooters[i].Active) {
				if (shooterIndex == _shooters.size()) {
					shooterIndex = i;
				}
			} else if (_shooters[i].Anchor.lock().get() == anchor) {
				shooterIndex = i;
				break;
			}
		}
		if (shooterIndex >= NoEmitter) {
			return NoEmitter;
		}
		if (shooterIndex == _shooters.size()) {
			_shooters.emplace_back().Active = false;
		}
		Shooter& shooter = _shooters[shooterIndex];
		if (!shooter.Active) {
			shooter.Anchor = anchor->shared_from_this();
			shooter.Pos = anchor->GetPos();
			shooter.Velocity = GetCarriedSpeed(anchor->GetSpeed());
			shooter.Active = true;
		}
		shooter.Idle = 0.0f;

		if (index == _emitters.size()) {
			_emitters.emplace_back();
		}
		Emitter& em = _emitters[index];
		em.Center = pos;
		em.Sum = Vector2f::Zero;
		// The gas leaves the gun with most of the motion of the shooter, but in a fast fall the air holds it back
		const Vector2f speed = GetCarriedSpeed(anchor->GetSpeed());
		const float fall = std::clamp((speed.Y - 2.0f) / 6.0f, 0.0f, 1.0f);
		em.Drift = Vector2f(speed.X * 0.75f, speed.Y * 0.75f * (1.0f - 0.6f * fall));
		em.Ride = Vector2f::Zero;
		em.Stretch = Vector2f::Zero;
		em.Count = 0;
		em.Seed = _random.Next();
		em.Age = 0.0f;
		em.Shooter = (std::uint16_t)shooterIndex;
		em.Active = false;
		// Fired into a cloud that still hangs there, it does the same on walls, so the two don't part
		for (const Emitter& other : _emitters) {
			if (other.Active && (other.Center - pos).SqrLength() < 32.0f * 32.0f) {
				em.Seed = other.Seed;
				break;
			}
		}
		em.Active = true;
		return (std::uint16_t)index;
	}

	void EffectSystem::UpdateEmitters(float timeMult)
	{
		for (Shooter& s : _shooters) {
			if (!s.Active) {
				continue;
			}
			s.Idle += timeMult;
			if (s.Idle >= ShooterFrames) {
				s.Active = false;
				s.Anchor.reset();
				continue;
			}

			Vector2f velocity = Vector2f::Zero;
			if (auto anchor = s.Anchor.lock()) {
				Vector2f pos = anchor->GetPos();
				Vector2f delta = pos - s.Pos;
				s.Pos = pos;
				// A warp is no movement that would push the smoke
				if (delta.SqrLength() < 40.0f * 40.0f) {
					velocity = GetCarriedSpeed(delta / std::max(timeMult, 0.05f));
				}
			}
			s.Velocity += (velocity - s.Velocity) * std::min(1.0f, 0.5f * timeMult);
		}

		for (std::size_t i = 0; i < _gusts.size();) {
			Gust& g = _gusts[i];
			g.Age += timeMult;
			if (g.Age >= GustFrames) {
				_gusts[i] = _gusts.back();
				_gusts.pop_back();
				continue;
			}
			// The whirls travel on with what they carry, widen and die down
			const float decay = std::exp(-timeMult / GustDecay);
			g.Pos += g.Dir * (g.Strength * 0.45f * timeMult);
			g.Strength *= decay;
			g.Swirl *= decay;
			g.Burst *= decay;
			g.Radius += 0.3f * timeMult;
			i++;
		}

		for (Emitter& em : _emitters) {
			if (!em.Active) {
				continue;
			}
			em.Age += timeMult;
			if (em.Age >= EmitterFrames) {
				em.Active = false;
				continue;
			}

			if (em.Count > 0) {
				em.Center = em.Sum / (float)em.Count;
			}
			em.Sum = Vector2f::Zero;
			em.Count = 0;

			// The shooter pushes the whole cloud along while passing through it, and the air slows it down again
			const Shooter& shooter = _shooters[em.Shooter];
			constexpr float BodyRadius = 24.0f;
			float distance = (em.Center - shooter.Pos).Length();
			if (distance < BodyRadius) {
				float weight = 1.0f - distance / BodyRadius;
				weight *= weight;
				em.Drift += (shooter.Velocity - em.Drift) * std::min(1.0f, 0.12f * weight * timeMult);
			}
			em.Drift *= std::exp(-2.2f / 60.0f * timeMult);
		}

		// Clouds that overlap drag each other along, so they move as one mass of smoke
		constexpr float CouplingRadius = 36.0f;
		for (std::size_t i = 0; i < _emitters.size(); i++) {
			Emitter& a = _emitters[i];
			if (!a.Active) {
				continue;
			}
			for (std::size_t j = i + 1; j < _emitters.size(); j++) {
				Emitter& b = _emitters[j];
				const float sqrDistance = (a.Center - b.Center).SqrLength();
				if (!b.Active || sqrDistance >= CouplingRadius * CouplingRadius) {
					continue;
				}
				const float weight = 1.0f - std::sqrt(sqrDistance) / CouplingRadius;
				const Vector2f pull = (b.Drift - a.Drift) * std::min(0.5f, 0.1f * weight * timeMult);
				a.Drift += pull;
				b.Drift -= pull;
			}
		}

		for (Emitter& em : _emitters) {
			if (!em.Active) {
				continue;
			}
			// What is still to come out follows the gun part of the way, so a moving gun trails its smoke in one piece
			constexpr float MaxRide = 2.0f;
			Vector2f ride = (_shooters[em.Shooter].Velocity - em.Drift) * 0.4f;
			const float rideSpeed = ride.Length();
			em.Ride = (rideSpeed > MaxRide ? ride * (MaxRide / rideSpeed) : ride);
			// The air it flies through draws the cloud out
			const float speed = em.Drift.Length();
			em.Stretch = (speed > 0.2f ? em.Drift * (0.003f * std::min(speed, 5.0f) / (speed * speed)) : Vector2f::Zero);
		}
	}

	Vector2f EffectSystem::GetWind(const Particle& p, Vector2f drift) const
	{
		Vector2f wind = Vector2f::Zero;

		for (const Gust& g : _gusts) {
			// A shot blows away what other shots left in the air, not its own smoke
			float older = 1.0f;
			if (g.Emitter == NoEmitter) {
				older = (p.Age - g.Age - 1.0f) / 6.0f;
				if (older <= 0.0f) {
					continue;
				}
			} else if (p.Emitter == g.Emitter) {
				continue;
			}
			const Vector2f r = (p.Pos - g.Pos) / g.Radius;
			const float sqrDistance = r.SqrLength();
			if (sqrDistance > 5.0f) {
				continue;
			}
			const float e = std::exp(-sqrDistance) * std::min(older, 1.0f);
			const float along = r.X * g.Dir.X + r.Y * g.Dir.Y;
			const float across = r.Y * g.Dir.X - r.X * g.Dir.Y;
			const float forward = g.Strength * e * (1.0f - 2.0f * across * across);
			const float sideways = g.Strength * e * 2.0f * across * along;
			const float turn = g.Swirl * g.Radius * e;
			const float out = g.Burst * e;
			wind.X += g.Dir.X * forward - g.Dir.Y * sideways - r.Y * turn + r.X * out;
			wind.Y += g.Dir.Y * forward + g.Dir.X * sideways + r.X * turn + r.Y * out;
		}

		// A body pushes the air ahead out of its way and pulls the air behind along
		constexpr float BodyRadius = 18.0f;
		for (const Shooter& s : _shooters) {
			if (!s.Active) {
				continue;
			}
			const Vector2f r = (p.Pos - s.Pos) / BodyRadius;
			const float sqrDistance = r.SqrLength();
			if (sqrDistance > 5.0f) {
				continue;
			}
			// Against the air of the cloud, which may be moving along already
			const Vector2f motion = s.Velocity - drift;
			const float speed = motion.Length();
			if (speed < 0.4f) {
				continue;
			}
			const Vector2f dir = motion / speed;
			const float strength = 0.5f * (speed - 0.4f) * std::exp(-sqrDistance);
			const float along = r.X * dir.X + r.Y * dir.Y;
			const float across = r.Y * dir.X - r.X * dir.Y;
			const float forward = strength * (1.0f - 2.0f * across * across);
			const float sideways = strength * 2.0f * across * along;
			wind.X += dir.X * forward - dir.Y * sideways;
			wind.Y += dir.Y * forward + dir.X * sideways;
		}

		return wind;
	}

	void EffectSystem::UpdateParticles(float timeMult)
	{
		Tiles::TileMap* tiles = _levelHandler->TileMap();

		for (std::size_t i = 0; i < _particles.size();) {
			Particle& p = _particles[i];
			p.Age += timeMult;
			if (p.Age >= p.Life) {
				// Some flames burn out into a wisp of smoke
				const bool smokes = (p.Kind == ParticleKind::Flame && (p.Flags & FlagSmokes) != 0);
				const Vector2f pos = p.Pos;
				const std::uint16_t depth = p.Depth;
				_particles[i] = _particles.back();
				_particles.pop_back();
				if (smokes) {
					SpawnSmoke(pos, (std::uint16_t)(depth - 1));
				}
				continue;
			}
			// The cloud drifts as one, the puffs still to come out included, so it stays together
			Vector2f drift = Vector2f::Zero;
			Vector2f cloudDrift = Vector2f::Zero;
			if (p.Emitter != NoEmitter) {
				Emitter& em = _emitters[p.Emitter];
				cloudDrift = em.Drift;
				drift = em.Drift * timeMult;
				if (p.Age >= 0.0f) {
					em.Sum += p.Pos;
					em.Count++;
					drift += em.Stretch * (Vector2f::Dot(p.Pos - em.Center, em.Drift) * timeMult);
				} else {
					drift += em.Ride * timeMult;
				}
			}
			if (p.Age < 0.0f) {
				p.Pos += drift;
				i++;
				continue;
			}
			// Smoke goes with the air that later shots and passing bodies set in motion
			if (p.Kind == ParticleKind::Puff && (!_gusts.empty() || !_shooters.empty())) {
				drift += GetWind(p, cloudDrift) * timeMult;
			}

			if (p.Drag > 0.0f) {
				p.Speed *= std::exp(-p.Drag * timeMult);
			}
			if (p.Curl != 0.0f) {
				p.Speed = Rotate(p.Speed, p.Curl * timeMult);
			}
			if ((p.Flags & FlagKinked) != 0) {
				p.Timer -= timeMult;
				if (p.Timer <= 0.0f) {
					p.Speed = Rotate(p.Speed, (_random.NextBool() ? 1.0f : -1.0f) * _random.FastFloat(0.6f, 1.3f));
					p.Timer = _random.FastFloat(1.5f, 3.3f);
				}
			}
			p.Speed.Y += p.Gravity * timeMult;

			Vector2f next = p.Pos + p.Speed * timeMult + drift;
			if (p.Kind == ParticleKind::Puff && tiles != nullptr) {
				// Most of the smoke spreads along walls and floors, the rest drifts on as if it went around them; a cloud
				// of muzzle smoke does either as a whole, so it doesn't come apart
				const std::uint32_t h = Hash(p.Emitter != NoEmitter ? _emitters[p.Emitter].Seed : (std::uint32_t)(p.Life * 997.0f), 0x5A0Cu);
				const bool ofExplosion = ((p.Flags & FlagBounce) != 0);
				if ((ofExplosion || (h % 10) < 7) && (p.Flags & FlagGlow) == 0 && !tiles->IsTilePointEmpty((std::int32_t)next.X, (std::int32_t)next.Y, false) &&
					tiles->IsTilePointEmpty((std::int32_t)p.Pos.X, (std::int32_t)p.Pos.Y, false)) {
					bool blockedX = !tiles->IsTilePointEmpty((std::int32_t)next.X, (std::int32_t)p.Pos.Y, false);
					bool blockedY = !tiles->IsTilePointEmpty((std::int32_t)p.Pos.X, (std::int32_t)next.Y, false);
					if (!blockedX && !blockedY) {
						blockedX = true;
						blockedY = true;
					}
					if (blockedY) {
						// Along the floor or the ceiling, each puff to its own side
						const float side = ((ofExplosion ? p.Speed.X > 0.0f : (h & 0x100) != 0) ? 1.0f : -1.0f);
						p.Speed.X += side * std::abs(p.Speed.Y) * 0.6f;
						p.Speed.Y *= -0.15f;
						next.Y = p.Pos.Y;
					}
					if (blockedX) {
						// Up along the wall, as smoke rises
						p.Speed.Y -= std::abs(p.Speed.X) * 0.5f;
						p.Speed.X *= -0.15f;
						next.X = p.Pos.X;
					}
				}
			} else if (p.Kind == ParticleKind::Drop && tiles != nullptr && !tiles->IsTilePointEmpty((std::int32_t)next.X, (std::int32_t)next.Y, p.Speed.Y > 0.0f)) {
				// Burns out where it lands
				p.Life = std::min(p.Life, p.Age + 1.0f);
				p.Speed = Vector2f::Zero;
				next = p.Pos;
			} else if ((p.Flags & FlagBounce) != 0 && tiles != nullptr &&
				!tiles->IsTilePointEmpty((std::int32_t)next.X, (std::int32_t)next.Y, p.Speed.Y > 0.0f)) {
				if (p.Speed.Y > 0.0f && tiles->IsTilePointEmpty((std::int32_t)next.X, (std::int32_t)p.Pos.Y, false)) {
					if (p.Kind == ParticleKind::Chip && p.Speed.Y < 130.0f / 60.0f) {
						// Comes to rest and fades soon after
						p.Speed = Vector2f::Zero;
						p.Gravity = 0.0f;
						p.Life = std::min(p.Life, p.Age + 30.0f);
					} else {
						p.Speed.Y *= (p.Kind == ParticleKind::Chip ? -0.25f : -0.45f);
						p.Speed.X *= 0.7f;
					}
				} else {
					p.Speed.X *= -0.5f;
				}
				next = p.Pos;
			}
			p.Pos = next;
			i++;
		}
	}

	void EffectSystem::UpdateAttachments(float timeMult)
	{
		for (auto& a : _attachments) {
			if (!a.Active) {
				continue;
			}
			a.Age += timeMult;
			if (!a.Released && _frame - a.LastUpdateFrame > 3) {
				ReleaseAttachment(a);
			}

			switch (a.Type) {
				case AttachmentType::Tracer: {
					if (a.Released) {
						a.Length -= a.Fade * timeMult;
						if (a.Length <= 0.0f) {
							a.Active = false;
						}
					}
					break;
				}
				case AttachmentType::Plasma: {
					if (a.Released) {
						a.Active = false;
						break;
					}
					// Motes flung off the corona, streaking back
					const std::int32_t quality = ScaleCount(2);
					if (quality > 0 && _random.FastFloat() < (quality == 2 ? 0.3f : 0.15f) * timeMult) {
						float angle = atan2Approx(a.Dir.Y, a.Dir.X) + _random.FastFloat(-2.4f, 2.4f);
						float s, c;
						sincosApprox(angle, s, c);
						Vector2f out = Vector2f(c, s);
						if (Particle* p = AddParticle(ParticleKind::Spark, a.Pos + out * (a.Width + 1.0f),
								a.Velocity * 0.3f + out * (_random.FastFloat(60.0f, 130.0f) / 60.0f), _random.FastFloat(0.12f, 0.3f) * 60.0f,
								EffectLook::Plasma, a.Depth)) {
							p->Drag = 4.0f / 60.0f;
							p->Flags = FlagGlow;
						}
					}
					break;
				}
				case AttachmentType::Flame: {
					const std::int32_t quality = ScaleCount(2);
					if (a.Released) {
						// What's left of the flame goes up in a wisp of smoke
						a.Active = false;
						if (quality > 0 && (quality == 2 || _random.NextBool())) {
							Vector2f speed = a.Velocity * 0.2f + Vector2f(_random.FastFloat(-4.0f, 4.0f), -_random.FastFloat(12.0f, 22.0f)) / 60.0f;
							if (Particle* p = AddParticle(ParticleKind::Puff, a.Pos - Vector2f(0.0f, 3.0f), speed, _random.FastFloat(1.0f, 1.5f) * 60.0f,
									EffectLook::Smoke, (std::uint16_t)(a.Depth - 1))) {
								p->Size = 2.5f;
								p->SizeEnd = _random.FastFloat(7.0f, 10.0f);
								p->Drag = 1.5f / 60.0f;
								p->Gravity = -20.0f / 3600.0f;
								p->Alpha = 0.45f;
								p->Shade = 1;
							}
						}
						break;
					}
					// Burning drops shaken off the flame, they fall to the ground trailing fire and burn out there
					if (quality > 0 && _random.FastFloat() < (quality == 2 ? 0.016f : 0.008f) * a.Intensity * timeMult) {
						Vector2f speed = a.Velocity * _random.FastFloat(0.3f, 0.6f) + Vector2f(0.0f, _random.FastFloat(-15.0f, 30.0f) / 60.0f);
						Vector2f at = a.Pos + Vector2f(_random.FastFloat(-3.0f, 3.0f), _random.FastFloat(-2.0f, 3.0f));
						if (Particle* p = AddParticle(ParticleKind::Drop, at, speed, _random.FastFloat(1.2f, 1.8f) * 60.0f, a.Look, (std::uint16_t)(a.Depth + 1))) {
							p->Gravity = 480.0f / 3600.0f;
							p->Drag = 0.6f / 60.0f;
						}
					}
					break;
				}
				case AttachmentType::Trail: {
					if (a.Released) {
						a.Active = false;
						break;
					}
					// Embers blown off the flame
					if (ScaleCount(2) > 1 && _random.FastFloat() < 0.35f * timeMult) {
						float angle = atan2Approx(-a.Dir.Y, -a.Dir.X) + _random.FastFloat(-0.5f, 0.5f);
						float s, c;
						sincosApprox(angle, s, c);
						Vector2f at = a.Pos - a.Dir * (4.0f * a.Width);
						if (Particle* p = AddParticle(ParticleKind::Spark, at, Vector2f(c, s) * (_random.FastFloat(40.0f, 140.0f) / 60.0f),
								_random.FastFloat(0.15f, 0.35f) * 60.0f, EffectLook::Fire, a.Depth)) {
							p->Drag = 2.2f / 60.0f;
							p->Gravity = 0.45f * 950.0f / 3600.0f;
							p->Shade = 1;
						}
					}
					break;
				}
			}
		}
	}

	SmallVector<float, 0>& EffectSystem::GetVertices(std::uint16_t depth, DrawMode mode, const Texture* texture, std::int32_t paletteOffset)
	{
		for (const DrawGroup& group : _groups) {
			if (group.Depth == depth && group.Mode == mode && group.SpriteTexture == texture && group.PaletteOffset == paletteOffset) {
				return *_vertexBuffers[group.VerticesIndex];
			}
		}
		if (_vertexBuffersUsed >= (std::int32_t)_vertexBuffers.size()) {
			_vertexBuffers.push_back(std::make_unique<SmallVector<float, 0>>());
		}
		std::int32_t index = _vertexBuffersUsed++;
		SmallVector<float, 0>& vertices = *_vertexBuffers[index];
		vertices.clear();
		_groups.push_back({ texture, paletteOffset, index, depth, mode });
		return vertices;
	}

	void EffectSystem::DrawParticles(const Rectf& cullRect)
	{
		for (const Particle& p : _particles) {
			if (p.Age < 0.0f || !cullRect.Contains(p.Pos)) {
				continue;
			}

			float u = p.Age / p.Life;
			float k = 1.0f - u;
			switch (p.Kind) {
				case ParticleKind::Spark: {
					float speed = p.Speed.Length();
					Vector2f dir = (speed > 0.001f ? p.Speed / speed : Vector2f(1.0f, 0.0f));
					if ((p.Flags & FlagWarm) != 0) {
						// A spark of an explosion, a streak as long as it is fast that thins out behind it and cools down to red
						const float streak = std::min(1.5f + speed * 2.4f, 15.0f);
						const float heat = (float)p.Shade + u * u * 5.0f;
						const float solid = std::min(1.0f, k * 2.5f) * p.Alpha;
						auto& body = GetVertices(p.Depth, DrawMode::Alpha);
						PutTaper(body, p.Pos - dir * streak, p.Pos - dir * (streak * 0.45f), 0.3f, 0.9f, GetLookColorBlended(p.Look, heat + 3.5f, 0.55f * solid));
						PutTaper(body, p.Pos - dir * (streak * 0.45f), p.Pos, 0.9f, 1.4f, GetLookColorBlended(p.Look, heat + 1.0f, solid));
						PutRect(body, std::floor(p.Pos.X), std::floor(p.Pos.Y), 1.0f, 1.0f, GetLookColorBlended(p.Look, heat, solid));
						PutGlowLine(GetVertices(p.Depth, DrawMode::Additive), p.Pos - dir * (streak * 0.6f), p.Pos + dir, 5.0f, GetLookColorBlended(p.Look, heat + 3.0f, 0.3f * k));
						break;
					}
					float length = std::min(9.0f, 1.0f + speed * 60.0f * 0.022f);
					std::int32_t head = p.Shade + (k > 0.6f ? 0 : (k > 0.3f ? 1 : 2));
					std::int32_t tail = (k > 0.5f ? head + 1 : head + 3);
					// Cools down and fades out over its whole life
					float alpha = std::min(1.0f, k * 1.6f) * p.Alpha;
					auto& v = GetVertices(p.Depth, (p.Flags & FlagTranslucent) != 0 ? DrawMode::Alpha : DrawMode::Additive);
					PutLine(v, p.Pos - dir * length, p.Pos - dir * (length * 0.4f), 1.0f, GetLookColor(p.Look, tail, alpha));
					PutLine(v, p.Pos - dir * (length * 0.45f), p.Pos, 1.0f, GetLookColor(p.Look, head, alpha));
					if ((p.Flags & FlagGlow) != 0) {
						PutDisc(v, p.Pos, 3.0f, GetLookColor(p.Look, head, 0.45f * k * alpha));
					}
					break;
				}
				case ParticleKind::Mote:
				case ParticleKind::Chip: {
					if ((p.Flags & FlagBlink) != 0 && (Hash(_frame >> 2, (std::uint32_t)(p.Life * 997.0f)) % 4) == 0) {
						break;
					}
					bool additive = ((p.Flags & FlagAdditive) != 0);
					std::int32_t shade = p.Shade + (std::int32_t)(u * (p.Kind == ParticleKind::Mote ? 3.0f : 2.0f));
					float alpha = (u < 0.7f ? 1.0f : (1.0f - u) / 0.3f) * p.Alpha;
					auto& v = GetVertices(p.Depth, additive ? DrawMode::Additive : DrawMode::Alpha);
					float speed = p.Speed.Length() * 60.0f;
					if (additive && speed > 30.0f) {
						Vector2f dir = p.Speed.Normalized();
						PutLine(v, p.Pos - dir * (speed > 85.0f ? 2.4f : 1.2f), p.Pos, 1.0f, GetLookColor(p.Look, shade + 1, alpha * 0.7f));
					}
					PutRect(v, std::floor(p.Pos.X), std::floor(p.Pos.Y), p.Size, p.Size, GetLookColor(p.Look, shade, alpha));
					break;
				}
				case ParticleKind::Puff: {
					// Drawn below, all of them together
					break;
				}
				case ParticleKind::Glow: {
					PutDisc(GetVertices(p.Depth, DrawMode::Additive), p.Pos, p.Size, GetLookColor(p.Look, p.Shade, p.Alpha * k * k));
					break;
				}
				case ParticleKind::Drop: {
					// Its trail is where it was a moment ago, cooler and smaller the further back; then the drop itself
					auto& v = GetVertices(p.Depth, DrawMode::Alpha);
					for (std::int32_t j = 3; j >= 1; j--) {
						const float back = (float)j * 1.2f;
						if (p.Age < back) {
							continue;
						}
						const Vector2f at = p.Pos - p.Speed * back + Vector2f(0.0f, 0.5f * p.Gravity * back * back);
						PutFirePuff(v, at, 1.0f - std::min(0.99f, (float)j * 0.24f + u * 0.4f), 1.1f - 0.2f * (float)j, 0.3f, p.Look);
					}
					PutRect(v, std::floor(p.Pos.X), std::floor(p.Pos.Y), 1.0f, 1.0f, GetLookColor(p.Look, k > 0.5f ? 0 : 2));
					PutDisc(GetVertices(p.Depth, DrawMode::Additive), p.Pos, 2.2f, GetLookColor(p.Look, 3, 0.45f * k));
					break;
				}
				case ParticleKind::Flame: {
					// Cools from yellow through orange to red as it rises and shrinks
					float shade = (float)p.Shade + std::pow(p.Age / 60.0f, 0.62f) * 7.0f;
					float radius = p.Size + (p.SizeEnd - p.Size) * u;
					PutDisc(GetVertices(p.Depth, DrawMode::Dithered), p.Pos, radius * 1.6f, GetLookColorBlended(p.Look, shade, std::min(1.0f, k * 2.0f)));
					PutDisc(GetVertices(p.Depth, DrawMode::Additive), p.Pos, radius * 2.2f, GetLookColorBlended(p.Look, shade + 1.5f, 0.12f * k));
					break;
				}
				case ParticleKind::Ripple: {
					// Both edges of a ring on the water seen from the side, the far one is shorter
					const float width = p.Size + (p.SizeEnd - p.Size) * std::sin(u * fPiOver2);
					const float alpha = p.Alpha * std::min(1.0f, p.Age * 0.25f) * k;
					auto& v = GetVertices(p.Depth, DrawMode::Alpha);
					const Vector2f right = Vector2f(1.0f, 0.0f);
					PutStretchedDisc(v, p.Pos + Vector2f(0.0f, -2.0f), right, width * 0.8f, 1.8f, GetLookColor(p.Look, p.Shade + 1, alpha * 0.8f));
					PutStretchedDisc(v, p.Pos + Vector2f(0.0f, 0.5f), right, width, 3.0f, GetLookColor(p.Look, p.Shade + 2, alpha * 0.9f));
					PutStretchedDisc(v, p.Pos + Vector2f(0.0f, 0.5f), right, width * 0.9f, 1.6f, GetLookColor(p.Look, p.Shade, alpha));
					break;
				}
				case ParticleKind::Twinkle: {
					std::uint32_t h = Hash(_frame >> 1, (std::uint32_t)(p.Life * 997.0f));
					if ((h % 3) == 0) {
						break;
					}
					auto& v = GetVertices(p.Depth, DrawMode::Additive);
					float x = std::floor(p.Pos.X), y = std::floor(p.Pos.Y);
					PutRect(v, x, y, 1.0f, 1.0f, GetLookColor(p.Look, p.Shade, k));
					if ((h % 5) == 0) {
						Colorf arm = GetLookColor(p.Look, p.Shade + 1, k);
						PutRect(v, x - 1.0f, y, 1.0f, 1.0f, arm);
						PutRect(v, x + 1.0f, y, 1.0f, 1.0f, arm);
						PutRect(v, x, y - 1.0f, 1.0f, 1.0f, arm);
						PutRect(v, x, y + 1.0f, 1.0f, 1.0f, arm);
					}
					break;
				}
			}
		}

		// The shaded bodies of all puffs first and their lit tops over them, so puffs that overlap read as one cloud
		for (std::int32_t pass = 0; pass < 2; pass++) {
			for (const Particle& p : _particles) {
				if (p.Kind != ParticleKind::Puff || p.Age < 0.0f || !cullRect.Contains(p.Pos)) {
					continue;
				}

				float u = p.Age / p.Life;
				if ((p.Flags & FlagGlow) != 0) {
					// Burning gas, the hottest in the middle; it cools down as it burns out
					const float size = p.Size + (p.SizeEnd - p.Size) * u;
					const float heat = (float)p.Shade + u * u * 5.0f;
					const float solid = p.Alpha * std::min(1.0f, 0.4f + p.Age * 0.3f) * std::min(1.0f, (1.0f - u) * 2.2f);
					const float speed = p.Speed.Length();
					const Vector2f dir = (speed > 0.001f ? p.Speed / speed : Vector2f(1.0f, 0.0f));
					const float length = size * (1.0f + p.Timer);
					auto& v = GetVertices(p.Depth, DrawMode::Dithered);
					if (pass == 0) {
						PutDisc(GetVertices(p.Depth, DrawMode::Additive), p.Pos, size * 2.8f, GetLookColorBlended(p.Look, heat + 2.0f, 0.14f * solid));
						PutStretchedDisc(v, p.Pos, dir, length * 1.6f, size * 1.6f, GetLookColorBlended(p.Look, heat + 2.0f, 0.85f * solid));
					} else {
						PutStretchedDisc(v, p.Pos, dir, length * 1.1f, size * 1.1f, GetLookColorBlended(p.Look, heat + 0.5f, 0.85f * solid));
						// Gone once it cools down, else every bit of gas would show its own core
						const float core = 1.0f - 1.7f * u;
						if (p.Shade <= 1 && core > 0.0f) {
							PutStretchedDisc(v, p.Pos - dir * (0.3f * (length - size)), dir, length * 0.6f, size * 0.7f, GetLookColorBlended(p.Look, heat - 1.0f, 0.8f * core * solid));
						}
					}
					continue;
				}
				float radius = p.Size + (p.SizeEnd - p.Size) * (1.0f - std::exp(-p.Age * (2.0f / 60.0f)));
				float alpha = p.Alpha * std::min(1.0f, p.Age * 0.5f) * std::pow(1.0f - u, 1.3f);
				// Darkens as it thins out
				float shade = (float)p.Shade + u * 3.0f;
				// A hint of the flame it came out of, only for a moment
				float warm = ((p.Flags & FlagWarm) != 0 ? 0.45f * std::exp(-14.0f * p.Age / 60.0f) : 0.0f);
				auto layer = [&](float shadeOffset, float alphaScale) {
					Colorf color = GetLookColorBlended(p.Look, shade + shadeOffset, alpha * alphaScale);
					return (warm > 0.01f ? Mix(color, GetLookColorBlended(EffectLook::Fire, 2.0f + shadeOffset, alpha * alphaScale), warm) : color);
				};

				auto& v = GetVertices(p.Depth, DrawMode::Dithered);
				if (pass == 0) {
					// Haze around smoke that was spread out, it joins the puffs that drifted apart
					if (p.Timer > 0.01f) {
						PutDisc(v, p.Pos, radius * 2.3f, layer(1.5f, 0.2f * p.Timer));
					}
					PutDisc(v, p.Pos + Vector2f(0.0f, 0.15f * radius), radius * 1.55f, layer(1.5f, 0.6f));
				} else {
					PutDisc(v, p.Pos + Vector2f(0.0f, -0.2f * radius), radius, layer(0.0f, 0.45f));
					PutDisc(v, p.Pos + Vector2f(-0.25f * radius, -0.4f * radius), radius * 0.6f, layer(-1.0f, 0.35f));
				}
			}
		}
	}

	void EffectSystem::PutFirePuff(SmallVector<float, 0>& v, Vector2f pos, float lifeLeft, float size, float frac, EffectLook look)
	{
		// A darker rim, a lit core up and to the left and a hot heart while it's young, burnt out into a soft blot
		const float age = 1.0f - lifeLeft;
		const float heat = std::min(0.999f, std::pow(age, 0.62f) + frac * 0.1f);
		const std::int32_t index = std::min(LookRampSize - 1, (std::int32_t)(heat * (float)LookRampSize));
		const float radius = size * (0.55f + 0.45f * std::min(1.0f, age * 7.0f)) * (1.0f - age * 0.55f);
		if (index >= LookRampSize - 1) {
			PutSolidDisc(v, pos, radius, GetLookColor(look, index, std::min(1.0f, lifeLeft * 3.0f) * 0.85f));
			return;
		}
		PutSolidDisc(v, pos, radius, GetLookColor(look, std::min(index + 2, LookRampSize - 1)));
		PutSolidDisc(v, pos + Vector2f(-0.16f, -0.22f) * radius, radius * 0.78f, GetLookColor(look, index));
		if (index <= 3 && radius > 1.8f) {
			PutSolidDisc(v, pos + Vector2f(-0.28f, -0.34f) * radius, radius * 0.36f, GetLookColor(look, std::max<std::int32_t>(index - 1, 0)));
		}
	}

	void EffectSystem::DrawAttachments(const Rectf& cullRect)
	{
		for (std::size_t index = 0; index < _attachments.size(); index++) {
			const Attachment& a = _attachments[index];
			if (!a.Active) {
				continue;
			}

			switch (a.Type) {
				case AttachmentType::Tracer: {
					if (a.HistoryCount < 2 || !cullRect.Contains(a.History[0])) {
						break;
					}
					float total = 0.0f;
					for (std::int32_t i = 0; i + 1 < a.HistoryCount; i++) {
						total += (a.History[i] - a.History[i + 1]).Length();
					}
					float visible = std::min(a.Length, total);
					if (visible < 1.0f) {
						break;
					}

					// Point at a distance from the head along the path the shot took
					std::int32_t segment = 0;
					float segmentStart = 0.0f;
					auto pointAt = [&](float distance) -> Vector2f {
						while (segment + 2 < a.HistoryCount) {
							float length = (a.History[segment] - a.History[segment + 1]).Length();
							if (segmentStart + length >= distance) {
								break;
							}
							segmentStart += length;
							segment++;
						}
						Vector2f from = a.History[segment], to = a.History[segment + 1];
						float length = (from - to).Length();
						float t = (length > 0.0f ? std::clamp((distance - segmentStart) / length, 0.0f, 1.0f) : 0.0f);
						return from + (to - from) * t;
					};

					// A white-hot slug, behind it a short tapering body of burning gas banded white, gold and orange, then
					// a line of single pixels cooling to red that breaks into dashes; the compound sputters, so brightness
					// ripples back along it. Drawn in the frame of the shot: x forward, the trace runs back from x = 0 along
					// y = 0.5, the slug is centered at x = 1.5, a little ahead of the shot, as the original sprite is
					constexpr float ShotX = -0.5f;
					const EffectLook look = (a.Look == EffectLook::Fire ? EffectLook::FireUpgraded : a.Look);
					const std::uint32_t seed = (std::uint32_t)index * 131u + a.Generation;
					const float length = std::max(a.Length, 1.0f);
					const float hot = length * 0.45f;
					const float t = a.Age / 60.0f;
					const float phase = fTwoPi * t / 0.6f;
					const float c = a.Dir.X, s = a.Dir.Y;
					const Vector2f origin = a.History[0] - Vector2f(ShotX * c - 0.5f * s, ShotX * s + 0.5f * c);
					auto toWorld = [&](float x, float y) {
						return origin + Vector2f(x * c - y * s, x * s + y * c);
					};
					auto heatAt = [&](float d) {
						float x = d * 0.12f - t * 40.0f;
						float cell = std::floor(x);
						float f = x - cell;
						f = f * f * (3.0f - 2.0f * f);
						float n0 = (float)(Hash((std::uint32_t)(std::int32_t)cell, seed) & 0xFFFFu) / 65535.0f;
						float n1 = (float)(Hash((std::uint32_t)(std::int32_t)cell + 1u, seed) & 0xFFFFu) / 65535.0f;
						float noise = (n0 + (n1 - n0) * f) * 2.0f - 1.0f;
						return 1.0f - std::pow(d / length, 0.8f) + noise * 0.12f + 0.08f * std::sin(d * 0.35f - phase * 9.0f);
					};
					auto centerAt = [&](float d) {
						return 0.5f + std::sin(d * 0.09f + phase * 2.0f) * (d / length) * 0.8f;
					};

					auto& body = GetVertices(a.Depth, DrawMode::Alpha);
					// Along the path the shot took, so it never reaches behind the muzzle either
					const float traceVisible = visible - ShotX;
					const float bodyLength = std::min(hot, traceVisible);
					if (bodyLength > 0.0f) {
						Vector2f corners[4] = { toWorld(1.0f, -4.0f), toWorld(1.0f, 5.0f), toWorld(-bodyLength - 1.0f, -4.0f), toWorld(-bodyLength - 1.0f, 5.0f) };
						float minX = corners[0].X, maxX = corners[0].X, minY = corners[0].Y, maxY = corners[0].Y;
						for (const Vector2f& corner : corners) {
							minX = std::min(minX, corner.X);
							maxX = std::max(maxX, corner.X);
							minY = std::min(minY, corner.Y);
							maxY = std::max(maxY, corner.Y);
						}
						for (std::int32_t py = (std::int32_t)std::floor(minY); py <= (std::int32_t)std::ceil(maxY); py++) {
							for (std::int32_t px = (std::int32_t)std::floor(minX); px <= (std::int32_t)std::ceil(maxX); px++) {
								const Vector2f p = Vector2f((float)px + 0.5f, (float)py + 0.5f) - origin;
								const float d = -(p.X * c + p.Y * s);
								if (d < 0.0f || d > bodyLength) {
									continue;
								}
								const float u = d / hot;
								const float halfWidth = (0.7f + 2.3f * std::pow(1.0f - u, 1.4f) * (0.9f + 0.1f * std::sin(d * 0.8f - phase * 12.0f))) * a.Width;
								const float v = std::abs(-p.X * s + p.Y * c - centerAt(d)) / halfWidth;
								if (v > 1.0f) {
									continue;
								}
								const float h = heatAt(d);
								const std::int32_t shade = (v < 0.38f ? (h > 0.8f ? 0 : 1) : (v < 0.7f ? (h > 0.75f ? 1 : (h > 0.6f ? 2 : 3)) : (u < 0.5f ? 3 : 4)));
								PutRect(body, (float)px, (float)py, 1.0f, 1.0f, GetLookColor(look, shade));
							}
						}
					}

					// The cold end, the dashes flicker and the last of it fades out in a dither
					const std::uint32_t dashSeed = seed ^ ((_frame >> 1) * 0x9E3779B9u);
					const Vector2f across = Vector2f(-s, c);
					std::int32_t lastX = INT32_MIN, lastY = INT32_MIN;
					for (float d = hot; d <= traceVisible; d += 0.5f) {
						const float u = d / length;
						if (u > 0.55f && (float)(Hash((std::uint32_t)(d / 3.0f), dashSeed) & 0xFFFFu) / 65535.0f < (u - 0.55f) * 1.6f) {
							continue;
						}
						const Vector2f at = pointAt(std::max(d + ShotX, 0.0f)) + across * (centerAt(d) - 0.5f);
						const std::int32_t px = (std::int32_t)std::floor(at.X), py = (std::int32_t)std::floor(at.Y);
						if (px == lastX && py == lastY) {
							continue;
						}
						lastX = px;
						lastY = py;
						const float alpha = (u < 0.85f ? 1.0f : (1.0f - u) / 0.15f);
						if (alpha < 1.0f && alpha <= BayerThresholds[((py & 3) << 2) | (px & 3)]) {
							continue;
						}
						const float h = heatAt(d);
						const std::int32_t shade = (h > 0.55f ? 2 : (h > 0.42f ? 3 : (h > 0.3f ? 4 : (h > 0.18f ? 5 : (h > 0.08f ? 6 : 7)))));
						PutRect(body, (float)px, (float)py, 1.0f, 1.0f, GetLookColor(look, shade));
					}

					// Light along the hot end and around the slug, smaller than in the recipe as the discs fall off slower
					auto& glow = GetVertices(a.Depth, DrawMode::Additive);
					const float wideGlow = std::min(length * 0.45f, traceVisible), narrowGlow = std::min(length * 0.2f, traceVisible);
					if (wideGlow > 2.0f) {
						PutGlowLine(glow, toWorld(-2.0f, 0.5f), toWorld(-wideGlow, 0.5f), 6.5f * a.Width, GetLookColor(look, 4, 0.35f));
					}
					if (narrowGlow > 2.0f) {
						PutGlowLine(glow, toWorld(-2.0f, 0.5f), toWorld(-narrowGlow, 0.5f), 3.2f * a.Width, GetLookColor(look, 1, 0.3f));
					}
					if (!a.Released) {
						PutDisc(glow, toWorld(1.5f, 0.5f), 13.0f * a.Width, GetLookColor(look, 4, 0.5f));
						PutDisc(glow, toWorld(2.5f, 0.5f), 4.3f * a.Width, GetLookColor(look, 0, 0.55f));

						// The slug, a white-hot round with a pale rim, as small as the original sprite
						static constexpr char Slug[3][6] = { ".pww.", "ywwwp", ".pww." };
						for (std::int32_t row = 0; row < 3; row++) {
							for (std::int32_t col = 0; col < 5; col++) {
								const char ch = Slug[row][col];
								if (ch == '.') {
									continue;
								}
								const Vector2f at = toWorld((float)col - 0.5f, (float)row - 0.5f);
								PutRect(body, std::floor(at.X), std::floor(at.Y), 1.0f, 1.0f,
									GetLookColor(look, ch == 'w' ? 0 : (ch == 'p' ? 1 : (ch == 'y' ? 2 : 3))));
							}
						}
					}
					break;
				}
				case AttachmentType::Flame: {
					// Its sprite is the flame, only what it sheds is drawn here
					break;
				}
				case AttachmentType::Plasma: {
					if (!a.Released && cullRect.Contains(a.Pos)) {
						DrawPlasma(a, (std::uint32_t)index * 131u + a.Generation);
					}
					break;
				}
				case AttachmentType::Trail: {
					if (a.Released || !cullRect.Contains(a.Pos)) {
						break;
					}
					// Flickering exhaust flame behind the head
					std::uint32_t h = Hash(_frame, (std::uint32_t)index * 977u + a.Generation);
					float length = (5.0f + 3.0f * (float)(h & 0xFF) / 255.0f) * a.Width;
					Vector2f back = -a.Dir;
					Vector2f base = a.Pos + back * (3.0f * a.Width);
					auto& v = GetVertices((std::uint16_t)(a.Depth - 1), DrawMode::Additive);
					PutTaper(v, base, base + back * (length * 0.3f), 2.2f * a.Width, 2.0f * a.Width, GetLookColor(a.Look, 0));
					PutTaper(v, base + back * (length * 0.3f), base + back * (length * 0.6f), 2.0f * a.Width, 1.4f * a.Width, GetLookColor(a.Look, 2));
					PutTaper(v, base + back * (length * 0.6f), base + back * length, 1.4f * a.Width, 0.3f * a.Width, GetLookColor(a.Look, 4));
					PutDisc(v, base, 6.0f * a.Width, GetLookColor(a.Look, 1, 0.35f));
					break;
				}
			}
		}
	}

	void EffectSystem::DrawPlasma(const Attachment& a, std::uint32_t seed)
	{
		// The blob is a field of balls - its body, three hot knots churning inside it, a wagging tail and droplets
		// that tear off the tail's end - shaded by how dense and how hot the field is; a corona crackles over its
		// skin and an ion streak trails along its path. Drawn in the frame of the shot, x forward, the reference
		// sizes scaled from its radius of 6 px
		constexpr std::int32_t MaxBalls = 24;
		const float radius = a.Width;
		const float scale = radius / 6.0f;
		const float t = a.Age / 60.0f;
		const float w = fTwoPi * t / 0.8f;
		const float c = a.Dir.X, s = a.Dir.Y;
		const Vector2f origin = a.Pos;
		auto toWorld = [&](float x, float y) {
			return origin + Vector2f(x * c - y * s, x * s + y * c);
		};
		auto random = [&](std::uint32_t key, std::uint32_t index) {
			return (float)(Hash(key, index) & 0xFFFFu) / 65535.0f;
		};
		// Levels of the reference, dark to bright, to the gradient of the look, bright to dark
		auto colorOf = [&](std::int32_t level, float alpha) {
			return GetLookColor(EffectLook::Plasma, 7 - level, alpha);
		};

		struct Ball {
			float X, Y, R, Heat, Core;
		};
		Ball balls[MaxBalls];
		std::int32_t count = 0;
		balls[count++] = { 0.0f, 0.0f, radius, 1.0f, 0.8f };
		static constexpr float KnotSpeeds[] = { 2.0f, -3.0f, 5.0f };
		for (std::int32_t i = 0; i < 3; i++) {
			float angle = w * KnotSpeeds[i] + (float)i * fTwoPi / 3.0f;
			float distance = radius * (0.5f + 0.1f * std::sin(w * 3.0f + (float)i * 2.0f));
			balls[count++] = { std::cos(angle) * distance - 0.4f * scale, std::sin(angle) * distance * 0.8f, radius * 0.32f, 1.0f, 1.0f };
		}
		for (std::int32_t i = 1; i <= 6; i++) {
			float r = radius * (0.62f - (float)i * 0.08f);
			float wag = std::sin(w * 2.0f - (float)i * 0.9f) * (0.3f + (float)i * 0.28f) * scale;
			balls[count++] = { -radius * (0.5f + (float)i * 0.42f), wag, r, 0.96f - (float)i * 0.05f, std::sqrt((5.2f - (float)i * 0.65f) * 0.3f) / r };
		}

		// Droplets clinging to the tail's end until the air tears them off, 11 of them every 0.8 s
		struct Drop {
			Vector2f Pos;
			float R, Age;
		};
		Drop drops[11];
		std::int32_t dropCount = 0;
		for (std::uint32_t i = 0; i < 11 && count < MaxBalls; i++) {
			const std::uint32_t key = seed * 31u + i;
			const float born = random(key, 1) * 0.8f;
			if (t < born) {
				continue;
			}
			const float life = 0.34f + random(key, 2) * 0.16f;
			const float age = std::fmod(t - born, 0.8f);
			if (age >= life) {
				continue;
			}
			const float k = age / life;
			const float pull = (450.0f + random(key, 3) * 350.0f) * scale;
			const float x = -radius * 2.9f - 0.5f * pull * age * age - random(key, 4) * 16.0f * scale * age;
			const float y = (std::sin(w * 2.0f - 5.4f + age * 12.0f) * 2.0f + (random(key, 5) * 60.0f - 30.0f) * age * (0.4f + age)) * scale;
			const float r = radius * (0.3f + random(key, 6) * 0.18f) * (1.0f - k * 0.6f);
			balls[count++] = { x, y, r, 0.97f * (1.0f - k * 0.75f), std::sqrt(std::max(0.0f, 1.0f - k * 1.3f) * 7.0f * 0.3f) / r };
			drops[dropCount++] = { Vector2f(x, y), r, k };
		}

		// The skin, where the field is dense enough; a deep rim, the body, a bright inner, a pale core and white
		// where the knots run hottest
		float minX = 0.0f, maxX = 0.0f, minY = 0.0f, maxY = 0.0f;
		for (std::int32_t i = 0; i < count; i++) {
			minX = std::min(minX, balls[i].X - balls[i].R * 2.0f);
			maxX = std::max(maxX, balls[i].X + balls[i].R * 2.0f);
			minY = std::min(minY, balls[i].Y - balls[i].R * 2.0f);
			maxY = std::max(maxY, balls[i].Y + balls[i].R * 2.0f);
		}
		const Vector2f corners[] = { toWorld(minX, minY), toWorld(maxX, minY), toWorld(minX, maxY), toWorld(maxX, maxY) };
		float worldMinX = corners[0].X, worldMaxX = corners[0].X, worldMinY = corners[0].Y, worldMaxY = corners[0].Y;
		for (const Vector2f& corner : corners) {
			worldMinX = std::min(worldMinX, corner.X);
			worldMaxX = std::max(worldMaxX, corner.X);
			worldMinY = std::min(worldMinY, corner.Y);
			worldMaxY = std::max(worldMaxY, corner.Y);
		}
		auto& v = GetVertices(a.Depth, DrawMode::Alpha);
		for (std::int32_t py = (std::int32_t)std::floor(worldMinY); py <= (std::int32_t)std::ceil(worldMaxY); py++) {
			for (std::int32_t px = (std::int32_t)std::floor(worldMinX); px <= (std::int32_t)std::ceil(worldMaxX); px++) {
				const Vector2f p = Vector2f((float)px + 0.5f, (float)py + 0.5f) - origin;
				const float lx = p.X * c + p.Y * s, ly = -p.X * s + p.Y * c;
				float density = 0.0f, heat = 0.0f, core = 0.0f;
				for (std::int32_t i = 0; i < count; i++) {
					const Ball& b = balls[i];
					const float dx = lx - b.X, dy = ly - b.Y;
					const float reach = b.R * 2.0f + 3.0f;
					if (std::abs(dx) > reach || std::abs(dy) > reach) {
						continue;
					}
					const float d2 = dx * dx + dy * dy;
					const float q = d2 / (4.0f * b.R * b.R);
					if (q < 1.0f) {
						const float contribution = (1.0f - q) * (1.0f - q) / 0.5625f;
						density += contribution;
						heat += contribution * b.Heat;
					}
					core += b.Core * b.Core * b.R * b.R / (d2 + 0.3f);
				}
				if (density < 1.0f) {
					continue;
				}
				std::int32_t level = (core > 10.0f ? 7 : (core > 4.6f ? 6 : (core > 2.2f ? 5 : (density > 1.4f ? 4 : 3))));
				const std::int32_t cap = (std::int32_t)std::round(2.0f + (heat / density) * 5.4f);
				if (lx > radius * 0.3f && level < 5) {
					level++;
				}
				PutRect(v, (float)px, (float)py, 1.0f, 1.0f, colorOf(std::max<std::int32_t>(2, std::min(level, cap)), 1.0f));
			}
		}

		// The corona, jagged arcs leaping off the skin and back and rays flickering round the rim, new every frame
		auto& glow = GetVertices(a.Depth, DrawMode::Additive);
		const std::uint32_t frameKey = Hash(_frame >> 1, seed);
		for (std::uint32_t j = 0; j < 3; j++) {
			const std::uint32_t key = frameKey + j * 7919u;
			const float startAngle = -2.3f + random(key, 1) * 4.6f;
			const float span = (0.45f + random(key, 2) * 0.45f) * (random(key, 3) < 0.5f ? -1.0f : 1.0f);
			const float height = (1.5f + random(key, 4) * 2.0f) * scale;
			Vector2f points[7];
			for (std::int32_t i = 0; i <= 6; i++) {
				const float angle = startAngle + span * (float)i / 6.0f;
				const float r = radius + 0.6f * scale + height * std::sin(fPi * (float)i / 6.0f) + (i % 6 != 0 ? (random(key, 10 + i) - 0.5f) * scale : 0.0f);
				points[i] = toWorld(std::cos(angle) * r - 0.4f * scale, std::sin(angle) * r * 0.92f);
			}
			const Colorf arcColor = colorOf(j != 0 ? 5 : 6, 1.0f);
			for (std::int32_t i = 1; i <= 6; i++) {
				PutPixelLine(v, points[i - 1], points[i], arcColor);
			}
			PutRect(v, std::floor(points[3].X), std::floor(points[3].Y), 1.0f, 1.0f, colorOf(7, 1.0f));
			PutDisc(glow, points[3], 3.2f * scale + 1.0f, colorOf(5, 0.4f));
		}
		for (std::uint32_t j = 0; j < 4; j++) {
			const std::uint32_t key = frameKey + (j + 9u) * 7919u;
			const float angle = -2.2f + random(key, 1) * 4.4f;
			const float length = (1.5f + random(key, 2) * 2.5f) * scale;
			const float r = radius + 1.0f;
			const Vector2f from = Vector2f(std::cos(angle) * r - 0.4f * scale, std::sin(angle) * r * 0.92f);
			PutPixelLine(v, toWorld(from.X, from.Y), toWorld(from.X + std::cos(angle) * length, from.Y + std::sin(angle) * length),
				colorOf((j % 2) != 0 ? 4 : 5, 1.0f));
		}

		// An ion streak left in the air along the path, rippling and cooling in steps; the light of the blob
		float travelled = 0.0f;
		for (std::int32_t i = 0; i + 1 < a.HistoryCount; i++) {
			travelled += (a.History[i] - a.History[i + 1]).Length();
		}
		std::int32_t segment = 0;
		float segmentStart = 0.0f;
		auto pointAt = [&](float distance) -> Vector2f {
			if (a.HistoryCount < 2) {
				return a.History[0] - a.Dir * distance;
			}
			while (segment + 2 < a.HistoryCount) {
				float length = (a.History[segment] - a.History[segment + 1]).Length();
				if (segmentStart + length >= distance) {
					break;
				}
				segmentStart += length;
				segment++;
			}
			Vector2f from = a.History[segment], to = a.History[segment + 1];
			float length = (from - to).Length();
			return from + (to - from) * (length > 0.0f ? std::clamp((distance - segmentStart) / length, 0.0f, 1.0f) : 0.0f);
		};
		const Vector2f across = Vector2f(-s, c);
		const float streakStart = radius * 3.2f, streakLength = 44.0f * scale;
		for (float d = streakStart; d < streakStart + streakLength && d <= travelled; d += 1.0f) {
			const float u = (d - streakStart) / streakLength;
			const float wave = std::sin(-d * 0.2f / scale + w * 2.0f) * (0.3f + u * 1.8f) * scale;
			const Vector2f at = pointAt(d) + across * wave;
			const std::int32_t px = (std::int32_t)std::floor(at.X), py = (std::int32_t)std::floor(at.Y);
			const float alpha = (u < 0.55f ? 1.0f : (1.0f - u) / 0.45f);
			if (alpha < 1.0f && alpha <= BayerThresholds[((py & 3) << 2) | (px & 3)]) {
				continue;
			}
			PutRect(v, (float)px, (float)py, 1.0f, 1.0f, colorOf(u < 0.2f ? 6 : (u < 0.45f ? 5 : 4), 1.0f));
			if (u < 0.3f) {
				const Vector2f below = at + across;
				PutRect(v, std::floor(below.X), std::floor(below.Y), 1.0f, 1.0f, colorOf(u < 0.15f ? 5 : 4, 1.0f));
			}
		}

		const float pulse = 0.85f + 0.15f * std::sin(w * 4.0f);
		PutDisc(glow, toWorld(-2.0f * scale, 0.0f), 18.0f * scale, colorOf(3, 0.8f * pulse));
		PutDisc(glow, toWorld(0.0f, 0.0f), 8.6f * scale, colorOf(4, 0.35f * pulse));
		PutDisc(glow, toWorld(scale, 0.0f), 3.8f * scale, colorOf(6, 0.3f * pulse));
		const float glowEnd = std::min(radius * 4.6f, travelled);
		if (glowEnd > radius) {
			PutGlowLine(glow, toWorld(-radius, 0.0f), toWorld(-glowEnd, 0.0f), 7.6f * scale, colorOf(3, 0.3f));
		}
		for (std::int32_t i = 0; i < dropCount; i++) {
			const Drop& drop = drops[i];
			const Vector2f at = toWorld(drop.Pos.X, drop.Pos.Y);
			if (drop.Age < 0.6f && drop.Pos.X < -radius * 3.5f) {
				PutRect(v, std::floor(at.X), std::floor(at.Y), 1.0f, 1.0f, colorOf(drop.Age < 0.3f ? 7 : 6, 1.0f));
			}
			PutDisc(glow, at, (3.0f + drop.R * 2.0f) * 0.54f, colorOf(2, 0.6f * (1.0f - drop.Age)));
		}
	}

	void EffectSystem::DrawFlashes(const Rectf& cullRect)
	{
		for (const Flash& f : _flashes) {
			if (!cullRect.Contains(f.Pos)) {
				continue;
			}

			// Fire flashes take the cream of the upgraded gradient for their inner flame
			const EffectLook look = (f.Look == EffectLook::Fire ? EffectLook::FireUpgraded : f.Look);
			if (f.Age < FlashFrames) {
				// The hero frame: white core, cream, yellow and an orange rim; then cream, yellow, orange and a red rim
				static constexpr std::int32_t BandShades[2][4] = { { 0, 1, 2, 5 }, { 1, 2, 4, 6 } };
				const std::int32_t frame = (f.Age < FlashFrames * 0.5f ? 0 : 1);
				Colorf colors[4];
				for (std::int32_t i = 0; i < 4; i++) {
					colors[i] = GetLookColor(look, BandShades[frame][i]);
				}
				const float x = std::round(f.Pos.X), y = std::round(f.Pos.Y);
				auto& v = GetVertices(f.Depth, DrawMode::Alpha);
				for (const FlashRun& run : f.Runs[frame]) {
					PutRect(v, x + (float)run.X, y + (float)run.Y, (float)run.Length, 1.0f, colors[run.Band]);
				}
			}

			// The pop of light around the muzzle
			const float pop = std::exp(-(f.Age / 60.0f + 0.008f) / 0.035f);
			auto& glow = GetVertices(f.Depth, DrawMode::Additive);
			PutDisc(glow, f.Pos + f.Dir * (4.0f * f.Scale), 30.0f * f.Scale, GetLookColor(look, 4, 0.5f * pop));
			PutDisc(glow, f.Pos + f.Dir * (2.0f * f.Scale), 8.0f * f.Scale, GetLookColor(look, 0, 0.5f * pop));
		}
	}

	void EffectSystem::DrawStars(const Rectf& cullRect)
	{
		for (const Star& star : _stars) {
			if (!cullRect.Contains(star.Pos)) {
				continue;
			}

			float lengthScale = 1.0f, widthScale = 1.0f;
			std::int32_t spikeCount = star.SpikeCount;
			if (star.Age < 1.5f) {
				// First frame at full size
			} else if (star.Age < 3.5f) {
				lengthScale = 1.25f;
				widthScale = 0.55f;
			} else if (star.Age < 5.5f) {
				// Only the long ray is left
				lengthScale = 1.1f;
				widthScale = 0.5f;
				spikeCount = 1;
			} else {
				spikeCount = 0;
			}

			auto& v = GetVertices(star.Depth, DrawMode::Alpha);
			for (std::int32_t i = 0; i < spikeCount; i++) {
				float s, c;
				sincosApprox(star.SpikeAngle[i], s, c);
				Vector2f dir = Vector2f(c, s);
				float length = star.SpikeLength[i] * lengthScale;
				float width = star.SpikeWidth[i] * widthScale;
				Vector2f p1 = star.Pos + dir * (length * 0.3f);
				Vector2f p2 = star.Pos + dir * (length * 0.6f);
				PutTaper(v, star.Pos, p1, width, width * 0.8f, GetLookColor(star.Look, 0, star.Alpha));
				PutTaper(v, p1, p2, width * 0.8f, width * 0.5f, GetLookColor(star.Look, 1, star.Alpha));
				PutTaper(v, p2, star.Pos + dir * length, width * 0.5f, 0.0f, GetLookColor(star.Look, 3, star.Alpha));
			}
			if (star.Age < 1.5f) {
				PutBlob(v, star.Pos, 3.2f * star.Scale, GetLookColor(star.Look, 0, star.Alpha));
			}

			float pop = std::exp(-star.Age / 2.7f) * star.Alpha;
			if (pop > 0.05f) {
				auto& glow = GetVertices(star.Depth, DrawMode::Additive);
				PutDisc(glow, star.Pos, 16.0f * star.Scale, GetLookColor(star.Look, 2, 0.6f * pop));
				PutDisc(glow, star.Pos, 6.0f * star.Scale, GetLookColor(star.Look, 0, 0.5f * pop));
			}
		}
	}

	void EffectSystem::DrawBodies(const Rectf& cullRect)
	{
		for (const auto& bodyPtr : _bodies) {
			const Body& b = *bodyPtr;
			// The tongues of flame reach above the body
			float x0 = b.Origin.X + (float)b.MinX, y0 = b.Origin.Y + (float)b.MinY - 16.0f;
			float x1 = b.Origin.X + (float)b.MaxX, y1 = b.Origin.Y + (float)b.MaxY;
			if (x1 < cullRect.X || x0 > cullRect.X + cullRect.W || y1 < cullRect.Y || y0 > cullRect.Y + cullRect.H) {
				continue;
			}

			// What the fire hasn't reached yet stays lit up by the bolt, white at first, then flickering over the sprite
			const float flash = std::max(1.0f - b.Age / IgniteFrames, 0.0f);
			const float struckBase = ((Hash(_frame >> 1, (std::uint32_t)(std::size_t)bodyPtr.get()) % 3) == 0 ? 0.58f : 0.72f);
			const float struckAlpha = struckBase + (1.0f - struckBase) * flash;
			auto& sprite = GetVertices(b.Depth, DrawMode::Sprite, b.SpriteTexture, b.PaletteOffset);
			auto& seam = GetVertices((std::uint16_t)(b.Depth + 1), DrawMode::Alpha);

			const std::int32_t total = (std::int32_t)b.Pixels.size();
			for (std::int32_t i = b.ReleasedCount; i < total; i++) {
				const BodyPixel& pixel = b.Pixels[i];
				const float x = b.Origin.X + (float)pixel.X, y = b.Origin.Y + (float)pixel.Y;
				const float w = (float)pixel.W, h = (float)pixel.H;
				const float d = pixel.Key - b.Front;
				const std::uint32_t hash = Hash((std::uint32_t)i, 0xB0D1u);
				if (d < 0.11f) {
					// White-hot right at the seam, then glowing and charred black with embers in it
					Colorf color;
					if (d < 0.025f) {
						color = ((Hash(_frame >> 1, (std::uint32_t)i) % 100) < 35 ? GetLookColor(EffectLook::Fire, 0) : GetLookColor(EffectLook::FireUpgraded, 1));
					} else if (d < 0.05f) {
						color = GetLookColor(EffectLook::Fire, (hash & 1) != 0 ? 2 : 3);
					} else if ((hash % 100) < 15) {
						color = GetLookColor(EffectLook::Fire, (Hash(_frame >> 2, (std::uint32_t)i) % 10) < 6 ? 4 : 5);
					} else {
						color = GetLookColor(EffectLook::Charcoal, 3 + (std::int32_t)(hash % 3));
					}
					PutRect(seam, x, y, w, h, color);
					continue;
				}

				const bool scorched = (d < 0.16f);
				if (!scorched && pixel.Edge) {
					// A blue outline crackling around the struck body
					PutRect(seam, x, y, w, h, GetLookColor(EffectLook::Volt, (Hash(_frame >> 1, (std::uint32_t)i) % 6) == 0 ? 3 : ((hash % 4) == 0 ? 5 : 4)));
					continue;
				}

				// The sprite itself, scorched close to the seam
				float u0 = (float)pixel.TexX * b.InvTextureSize.X, u1 = (float)(pixel.TexX + pixel.W) * b.InvTextureSize.X;
				float v0 = (float)pixel.TexY * b.InvTextureSize.Y, v1 = (float)(pixel.TexY + pixel.H) * b.InvTextureSize.Y;
				if (b.FlipX) {
					std::swap(u0, u1);
				}
				PutQuad(sprite, Vector2f(x, y), Vector2f(x + w, y), Vector2f(x + w, y + h), Vector2f(x, y + h),
					Vector2f(u0, v0), Vector2f(u1, v0), Vector2f(u1, v1), Vector2f(u0, v1),
					scorched ? Colorf(0.42f, 0.3f, 0.24f, 1.0f) : Colorf::White);
				if (!scorched) {
					PutRect(seam, x, y, w, h, GetLookColor(EffectLook::Volt, (hash % 7) == 0 ? 1 : 0, struckAlpha));
				}
			}

			const float strength = GetSeamStrength(b);
			if (strength <= 0.05f) {
				continue;
			}
			const float seamY = GetSeamY(b);
			const std::int32_t row = std::clamp<std::int32_t>((std::int32_t)seamY - b.MinY, 0, (std::int32_t)b.RowMinX.size() - 1);
			const float rowMin = (float)b.RowMinX[row], rowMax = (float)b.RowMaxX[row];
			if (rowMin >= rowMax) {
				continue;
			}

			// Tongues of flame licking up from the seam, fewer where the body is narrow
			static constexpr float LayerScale[] = { 1.0f, 0.75f, 0.52f, 0.3f };
			const float width = rowMax - rowMin;
			const float time = b.Age / 60.0f;
			const float baseY = b.Origin.Y + std::floor(seamY) + 1.0f;
			const std::int32_t count = std::clamp<std::int32_t>((std::int32_t)(width / 5.0f), 1, BodyTongues);
			for (std::int32_t k = 0; k < count; k++) {
				const float seed = b.TongueSeed[k];
				const float sway = std::sin(time * 9.0f + seed) * 1.2f + std::sin(time * 23.0f + seed * 2.0f) * 0.6f;
				const float flicker = 0.75f + 0.25f * std::sin(time * 17.0f + seed * 3.0f);
				const float height = b.TongueHeight[k] * flicker * strength * std::min(1.0f, width / 12.0f + 0.4f);
				const Vector2f base = Vector2f(std::floor(b.Origin.X + rowMin + ((float)k + b.TongueOffset[k]) * width / (float)count), baseY);
				for (std::int32_t layer = 0; layer < 4; layer++) {
					const float s = LayerScale[layer];
					const Colorf color = (layer == 3 ? GetLookColor(EffectLook::FireUpgraded, 1) : GetLookColor(EffectLook::Fire, 4 - layer));
					PutTaper(seam, base, base + Vector2f(sway * s, -height * s), 4.5f * s, 0.0f, color);
				}
			}

			auto& glow = GetVertices((std::uint16_t)(b.Depth + 1), DrawMode::Additive);
			const float glowY = b.Origin.Y + seamY;
			PutGlowLine(glow, Vector2f(b.Origin.X + rowMin - 2.0f, glowY), Vector2f(b.Origin.X + rowMax + 2.0f, glowY), 6.0f,
				GetLookColor(EffectLook::Fire, 3, 0.25f * strength));
			PutDisc(glow, Vector2f(b.Origin.X + (rowMin + rowMax) * 0.5f, glowY - 2.0f), width * 0.35f + 6.0f,
				GetLookColor(EffectLook::Fire, 4, 0.12f * strength));
		}
	}

	void EffectSystem::EmitCommands(RenderQueue& renderQueue)
	{
		if (_groups.empty()) {
			return;
		}

		auto& resolver = ContentResolver::Get();
		Shader* meshShader = resolver.GetShader(PrecompiledShader::EffectsMesh);
		if (meshShader == nullptr) {
			return;
		}
		Shader* ditherShader = resolver.GetShader(PrecompiledShader::EffectsMeshDither);
		if (ditherShader == nullptr) {
			ditherShader = meshShader;
		}

		const std::uint32_t maxQuadsPerChunk = RenderResources::GetMaxQuadsPerDraw(FloatsPerVertex);
		const std::uint16_t* indices = RenderResources::GetQuadIndices();

		for (const DrawGroup& group : _groups) {
			Shader* shader = meshShader;
			bool indexed = false;
			if (group.Mode == DrawMode::Dithered) {
				shader = ditherShader;
			} else if (group.Mode == DrawMode::Sprite) {
#if defined(TILEMAP_USE_SINGLE_DRAW)
				indexed = (group.PaletteOffset >= 0);
				shader = resolver.GetShader(indexed ? PrecompiledShader::TileMapMeshPalette : PrecompiledShader::TileMapMesh);
#else
				shader = nullptr;
#endif
				if (group.SpriteTexture == nullptr) {
					shader = nullptr;
				}
			}
			if (shader == nullptr) {
				continue;
			}

			SmallVector<float, 0>& vertices = *_vertexBuffers[group.VerticesIndex];
			const std::uint32_t totalQuads = (std::uint32_t)(vertices.size() / FloatsPerQuad);
			for (std::uint32_t firstQuad = 0; firstQuad < totalQuads; firstQuad += maxQuadsPerChunk) {
				const std::uint32_t count = std::min(maxQuadsPerChunk, totalQuads - firstQuad);

				if (_commandsUsed >= (std::int32_t)_commands.size()) {
					auto& newCommand = _commands.emplace_back(std::make_unique<RenderCommand>(RenderCommand::Type::Particle));
					newCommand->GetMaterial().SetBlendingEnabled(true);
				}
				RenderCommand* command = _commands[_commandsUsed++].get();

				// Commands are shared by all the groups, the previous frame could have used one with another shader
				if (command->GetMaterial().SetShader(shader)) {
					command->GetMaterial().ReserveUniformsDataMemory();
					if (auto* instanceBlock = command->GetInstanceBlock()) {
						if (auto* colorUniform = instanceBlock->GetUniform(Material::ColorUniformName)) {
							colorUniform->SetFloatValue(1.0f, 1.0f, 1.0f, 1.0f);
						}
					}
					if (auto* textureUniform = command->GetMaterial().Uniform(Material::TextureUniformName)) {
						textureUniform->SetIntValue(0);
					}
					if (auto* paletteUniform = command->GetMaterial().Uniform("uTexturePalette")) {
						paletteUniform->SetIntValue(1);
					}
				}
				command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha,
					group.Mode == DrawMode::Additive ? BlendingFactor::One : BlendingFactor::OneMinusSrcAlpha);

				auto& geometry = command->GetGeometry();
				geometry.SetElementsPerVertex(FloatsPerVertex);
				geometry.SetHostVertexPointer(vertices.data() + firstQuad * FloatsPerQuad);
				geometry.SetIndexCount(count * RenderResources::IndicesPerQuad);
				geometry.SetHostIndexPointer(indices);
				geometry.SetDrawParameters(PrimitiveType::Triangles, 0, count * RenderResources::VerticesPerQuad);

				command->SetTransformation(Matrix4x4f::Translation(0.0f, 0.0f, 0.0f));
				command->SetLayer(group.Depth);
#if defined(TILEMAP_USE_SINGLE_DRAW)
				if (group.Mode == DrawMode::Sprite) {
					// The texels are recolored through the palette, as the sprite they were taken from
					resolver.BindSpritePalette(*command, *group.SpriteTexture, indexed, (std::uint16_t)(indexed ? group.PaletteOffset : 0));
				}
#endif
				renderQueue.AddCommand(command);
			}
		}
	}
}
