#pragma once

#include "EffectEvent.h"
#include "EffectLooks.h"
#include "../LightEmitter.h"

#include "../../nCine/Base/Random.h"
#include "../../nCine/Graphics/RenderCommand.h"
#include "../../nCine/Graphics/RenderQueue.h"
#include "../../nCine/Graphics/SceneNode.h"
#include "../../nCine/Graphics/RHI/RhiFwd.h"
#include "../../nCine/Primitives/Colorf.h"

#include <Containers/SmallVector.h>

#include <memory>

using namespace Death::Containers;
using namespace nCine;

namespace Jazz2
{
	class ILevelHandler;
}

namespace Jazz2::Actors
{
	class ActorBase;
}

namespace Jazz2::Resources
{
	struct GenericGraphicResource;
	struct GraphicResource;
}

namespace Jazz2::Effects
{
	/**
		@brief Procedural effects of the weapons and explosions
		
		Tracers, smoke trails, sparks, flashes, explosions and the deaths of enemies killed by the Thunderbolt, simulated
		once per frame and drawn into one vertex stream per depth and blending with @ref PrecompiledShader::EffectsMesh,
		so all of them cost a few draws per viewport. Colors come from the level palette (see @ref EffectLook). Owned by
		the level handler as a node of the level scene, see @ref ILevelHandler::GetEffects().
	*/
	class EffectSystem : public SceneNode
	{
	public:
		/** @{ @name Constants */

		/** @brief Most particles alive at once */
#if defined(RHI_LOW_POWER_GPU)
		static constexpr std::int32_t MaxParticles = 1536;
#else
		static constexpr std::int32_t MaxParticles = 4096;
#endif

		/** @} */

		/** @brief Creates a new instance for a given level */
		EffectSystem(ILevelHandler* levelHandler);
		~EffectSystem() override;

		/** @brief Returns `true` if the effects can be drawn on this platform */
		static bool IsSupported();

		/** @brief Removes every effect, handles held by objects become invalid */
		void Clear();

		/** @brief Spawns a one-shot effect */
		void Spawn(const EffectEvent& e);

		/**
		 * @brief Creates a tracer, a white-hot slug with a burning tail
		 *
		 * The tail follows the path of the shot, so it bends around ricochets, and never reaches behind @p pos. It is
		 * @p length pixels long once the shot has gone that far.
		 */
		EffectHandle CreateTracer(Vector2f pos, EffectLook look, float length, float width, std::uint16_t depth);
		/** @brief Creates a smoke trail with a flame at its head, puffs are left behind as it moves */
		EffectHandle CreateTrail(Vector2f pos, EffectLook look, float scale, std::uint16_t depth);
		/** @brief Creates a flame that sheds burning drops as it moves and leaves a wisp of smoke when released */
		EffectHandle CreateFlame(Vector2f pos, EffectLook look, std::uint16_t depth);
		/**
		 * @brief Creates a blob of plasma with a crackling corona, its tail tearing into droplets, and an ion streak
		 *		behind it along its path
		 */
		EffectHandle CreatePlasma(Vector2f pos, float radius, std::uint16_t depth);
		/** @brief Moves the head of a tracer or a trail */
		void UpdateAttached(EffectHandle handle, Vector2f pos);
		/** @brief Sets how much an attached effect sheds, from 0 to 1, a flame dying down drops less */
		void SetAttachedIntensity(EffectHandle handle, float intensity);
		/** @brief Lets an attached effect fade out on its own, the handle becomes invalid */
		void ReleaseAttached(EffectHandle& handle);
		/** @brief Returns `true` if the effect of the handle still exists */
		bool IsAttached(EffectHandle handle) const;

		/**
		 * @brief Spawns the death of an enemy killed by the Thunderbolt from the pixels of its current frame
		 *
		 * The bolt burns away the lower half of the body at once and leaves the rest white-hot with a blue outline,
		 * then a glowing seam climbs it and its pixels char and burn away into embers, flames, ash and smoke. @p topLeft is where the frame's cell is drawn,
		 * an indexed frame is drawn in the palette row @p paletteOffset. Returns `false` if the frame has no collision mask
		 * to take the pixels from or its texels can't be drawn on this platform, the caller falls back to debris then.
		 */
		bool SpawnZapDeath(const Resources::GenericGraphicResource* base, std::int32_t paletteOffset, std::int32_t frame, Vector2f topLeft, bool facingLeft,
			std::uint16_t depth);

		/** @brief Adds the lights of the effects */
		void EmitLights(SmallVectorImpl<LightEmitter>& lights);
		/** @brief Called at the end of every frame, before the scene is drawn */
		void OnEndFrame();

		void OnUpdate(float timeMult) override;
		bool OnDraw(RenderQueue& renderQueue) override;

	private:
		enum class ParticleKind : std::uint8_t {
			Spark,
			Mote,
			Chip,
			Puff,
			Glow,
			Twinkle,
			Flame,
			// A burning drop trailing fire, it burns out where it hits the ground
			Drop,
			// A ring spreading on the water
			Ripple
		};

		enum class DrawMode : std::uint8_t {
			Alpha,
			Additive,
			// Translucency in a few dithered steps
			Dithered,
			// Pixels of a sprite, see DrawGroup::Texture
			Sprite
		};

		enum class AttachmentType : std::uint8_t {
			Tracer,
			Trail,
			Flame,
			Plasma
		};

		static constexpr std::uint8_t FlagAdditive = 0x01;
		// Smoke of an explosion with it always spreads along walls and floors, on to the side it was going
		static constexpr std::uint8_t FlagBounce = 0x02;
		// A puff with it is burning gas instead of smoke
		static constexpr std::uint8_t FlagGlow = 0x04;
		// Smoke that came out of fire, or a spark of an explosion, which cools down on its way
		static constexpr std::uint8_t FlagWarm = 0x08;
		static constexpr std::uint8_t FlagKinked = 0x10;
		static constexpr std::uint8_t FlagBlink = 0x20;
		static constexpr std::uint8_t FlagSmokes = 0x40;
		static constexpr std::uint8_t FlagTranslucent = 0x80;

		static constexpr std::int32_t TracerHistory = 12;
		static constexpr std::int32_t MaxLobes = 8;
		// A muzzle flash shows for two frames of 1/30 s, its glow lingers a little longer
		static constexpr float FlashFrames = 4.0f;
		static constexpr float FlashGlowFrames = 8.0f;
		// An emitter outlives the smoke it moves (the last wisp leaves after 0.35 s and lasts 1.45 s), so a particle
		// never refers to a slot that has been reused
		static constexpr float EmitterFrames = 132.0f;
		static constexpr std::uint16_t NoEmitter = UINT16_MAX;
		// A shooter outlives its emitters the same way
		static constexpr float ShooterFrames = EmitterFrames + 8.0f;
		static constexpr std::int32_t MaxGusts = 16;
		// How long the blast of a shot keeps pushing the smoke, it weakens by 1/e every GustDecay frames
		static constexpr float GustFrames = 30.0f;
		static constexpr float GustDecay = 7.0f;

		// Timeline of a Thunderbolt death, in frames: it ignites, then the seam climbs from the middle to the top
		static constexpr float IgniteFrames = 5.0f;
		static constexpr float BurnFrames = 26.0f;
		// Where the seam starts, the lower half of the body is gone right away
		static constexpr float BurnStart = 0.5f;
		static constexpr std::int32_t BodyTongues = 6;

		struct Particle {
			Vector2f Pos;
			Vector2f Speed;
			// Negative while the particle waits to appear
			float Age;
			float Life;
			float Size;
			float SizeEnd;
			// Drag per frame, the speed is multiplied by exp(-Drag * timeMult)
			float Drag;
			float Gravity;
			// Turning of the speed per frame, in radians
			float Curl;
			float Alpha;
			// Until the next kink; for a puff how much haze it has around it, from 0 to 1, or how much longer than wide
			// burning gas is along its way
			float Timer;
			std::uint16_t Depth;
			// The cloud it drifts with, see Emitter
			std::uint16_t Emitter;
			ParticleKind Kind;
			EffectLook Look;
			std::uint8_t Flags;
			std::uint8_t Shade;
		};

		struct Attachment {
			Vector2f History[TracerHistory];
			Vector2f Pos;
			Vector2f Dir;
			float Length;
			float Width;
			float Age;
			float Fade;
			float Distance;
			// Movement of the head per frame
			Vector2f Velocity;
			float Intensity;
			std::int32_t HistoryCount;
			// An effect its owner stopped moving is released, whatever happened to the owner
			std::uint32_t LastUpdateFrame;
			std::uint16_t Generation;
			std::uint16_t Depth;
			AttachmentType Type;
			EffectLook Look;
			bool Active;
			bool Released;
		};

		// Horizontal run of pixels of one color band of a muzzle flash, relative to the muzzle
		struct FlashRun {
			std::int8_t X;
			std::int8_t Y;
			std::uint8_t Length;
			// 0 the core, 1 the inner flame, 2 the body, 3 the ragged rim
			std::uint8_t Band;
		};

		struct Flash {
			std::weak_ptr<Actors::ActorBase> Anchor;
			// The hero frame and the cooler, smaller one after it, rasterized when the flash is spawned
			SmallVector<FlashRun, 0> Runs[2];
			Vector2f Offset;
			Vector2f Pos;
			Vector2f Dir;
			float Age;
			float Scale;
			std::uint16_t Depth;
			EffectLook Look;
			bool Anchored;
		};

		struct Star {
			Vector2f Pos;
			float Angle;
			float Age;
			float Scale;
			float SpikeAngle[9];
			float SpikeLength[9];
			float SpikeWidth[9];
			float Alpha;
			std::int32_t SpikeCount;
			std::uint16_t Depth;
			EffectLook Look;
		};

		// A cloud of muzzle smoke that drifts as one, carried by the shooter it came from
		struct Emitter {
			// Where the cloud is, from the puffs counted in the last update
			Vector2f Center;
			Vector2f Sum;
			// Movement of the whole cloud per frame
			Vector2f Drift;
			// Movement of the puffs still to come out on top of the drift, they follow the gun part of the way
			Vector2f Ride;
			// How fast the cloud is drawn out along its drift, times the drift
			Vector2f Stretch;
			std::int32_t Count;
			// What the cloud does on walls, the same for all its puffs and for the clouds it was fired into
			std::uint32_t Seed;
			float Age;
			// Who fired it, see Shooter
			std::uint16_t Shooter;
			bool Active;
		};

		// Someone who fired lately, the body moves the smoke it passes through
		struct Shooter {
			std::weak_ptr<Actors::ActorBase> Anchor;
			Vector2f Pos;
			// Smoothed movement per frame, as far as the smoke goes along with it
			Vector2f Velocity;
			// Frames since the last shot
			float Idle;
			bool Active;
		};

		// Blast of a shot, it pushes the smoke hanging there forward, rolls it back at the sides and blows it apart
		struct Gust {
			Vector2f Pos;
			Vector2f Dir;
			// Speed of the air in the middle per frame
			float Strength;
			// Turning of the air around the middle per frame, in radians
			float Swirl;
			// Speed of the air blown out of the middle to all sides per frame, it scatters the smoke
			float Burst;
			float Radius;
			float Age;
			// The cloud of the same shot, which it leaves alone
			std::uint16_t Emitter;
		};

		struct LightPulse {
			Vector2f Pos;
			float Age;
			float Life;
			float Intensity;
			float Brightness;
			float Radius;
			// A ring light whose radius grows by this much per frame, or 0 for a point light
			float RingSpeed;
		};

		struct BodyPixel {
			// Where the seam burns it, 0 at the feet, 1 at the top
			float Key;
			// Position in the cell of the frame
			std::int16_t X;
			std::int16_t Y;
			// Texel of the sprite sheet
			std::int16_t TexX;
			std::int16_t TexY;
			// Size of the block, smaller than the step only at the edges of the frame
			std::uint8_t W;
			std::uint8_t H;
			// On the outline of the body
			bool Edge;
		};

		struct Body {
			// Sorted by the key, so the pixels the seam has passed are the ones before ReleasedCount
			SmallVector<BodyPixel, 0> Pixels;
			// Extent of each row of the body, for the tongues of flame on the seam
			SmallVector<std::int16_t, 0> RowMinX;
			SmallVector<std::int16_t, 0> RowMaxX;
			const Texture* SpriteTexture;
			Vector2f InvTextureSize;
			Vector2f Origin;
			Vector2f Center;
			float Age;
			float Front;
			float TongueOffset[BodyTongues];
			float TongueHeight[BodyTongues];
			float TongueSeed[BodyTongues];
			std::int32_t PaletteOffset;
			std::int32_t MinX;
			std::int32_t MinY;
			std::int32_t MaxX;
			std::int32_t MaxY;
			std::int32_t Step;
			std::int32_t ReleasedCount;
			std::uint16_t Depth;
			bool FlipX;
		};

		struct DrawGroup {
			const Texture* SpriteTexture;
			std::int32_t PaletteOffset;
			std::int32_t VerticesIndex;
			std::uint16_t Depth;
			DrawMode Mode;
		};

		ILevelHandler* _levelHandler;
		RandomGenerator _random;
		SmallVector<Particle, 0> _particles;
		SmallVector<Attachment, 0> _attachments;
		SmallVector<Flash, 0> _flashes;
		SmallVector<Star, 0> _stars;
		SmallVector<LightPulse, 0> _pulses;
		SmallVector<Emitter, 0> _emitters;
		SmallVector<Shooter, 0> _shooters;
		SmallVector<Gust, 0> _gusts;
		SmallVector<std::unique_ptr<Body>, 0> _bodies;
		SmallVector<DrawGroup, 8> _groups;
		// Referenced until the frame is drawn, so each one is allocated separately and never moves
		SmallVector<std::unique_ptr<SmallVector<float, 0>>, 0> _vertexBuffers;
		SmallVector<std::unique_ptr<RenderCommand>, 0> _commands;
		std::int32_t _vertexBuffersUsed;
		std::int32_t _commandsUsed;
		std::uint32_t _frame;
		std::uint32_t _paletteRevision;
		// Of the last update, to turn how far an attached effect moved into a speed per frame
		float _timeMult;
		bool _wasEnabled;
		Colorf _lookColors[(std::int32_t)EffectLook::Count][LookRampSize];

		static std::uint32_t Hash(std::uint32_t a, std::uint32_t b);
		// Where the sprite of the actor is drawn, effects attached to it line up with its pixels
		static Vector2f GetDrawnPos(Actors::ActorBase* actor);
		// How far from its position the actor is drawn
		static Vector2f GetDrawnOffset(Actors::ActorBase* actor);

		void RefreshLookColors();
		Colorf GetLookColor(EffectLook look, std::int32_t shade, float alpha = 1.0f) const;
		// Between two entries of the gradient, for colors that change smoothly
		Colorf GetLookColorBlended(EffectLook look, float shade, float alpha) const;
		std::int32_t ScaleCount(std::int32_t count) const;
		Particle* AddParticle(ParticleKind kind, Vector2f pos, Vector2f speed, float life, EffectLook look, std::uint16_t depth);
		Attachment* GetAttachment(EffectHandle handle);
		const Attachment* GetAttachment(EffectHandle handle) const;
		EffectHandle AddAttachment(AttachmentType type, Vector2f pos, EffectLook look, std::uint16_t depth);
		void ReleaseAttachment(Attachment& a);
		std::uint16_t AddEmitter(Actors::ActorBase* anchor, Vector2f pos);
		// Movement of the air at a puff per frame, drift is that of its cloud
		Vector2f GetWind(const Particle& p, Vector2f drift) const;

		void SpawnRicochet(const EffectEvent& e);
		void SpawnMuzzleFlash(const EffectEvent& e);
		void SpawnFlash(const EffectEvent& e, Vector2f dir);
		void SpawnPop(const EffectEvent& e);
		void SpawnSmokePuff(const EffectEvent& e);
		void SpawnSmokePoof(const EffectEvent& e);
		void SpawnHitPuff(const EffectEvent& e);
		void SpawnFireBurst(const EffectEvent& e);
		void SpawnFireball(const EffectEvent& e);
		void SpawnFlare(const EffectEvent& e);
		void SpawnSplash(const EffectEvent& e);
		// A puff of an explosion, everything is in pixels and frames
		Particle* AddPuff(Vector2f pos, Vector2f speed, float life, EffectLook look, std::uint16_t depth, float size, float sizeEnd,
			float drag, float alpha, float delay = 0.0f);
		// The same of burning gas, its shade is where in the gradient it starts to cool down
		Particle* AddFire(Vector2f pos, Vector2f speed, float life, EffectLook look, std::uint16_t depth, float size, float sizeEnd,
			float drag, std::uint8_t shade, float stretch = 0.0f, float delay = 0.0f);
		// Puffs that spread up to the radius and hang there as one cloud, with a wisp curling off it; warm if it comes out of fire
		void SpawnSmokeCloud(Vector2f pos, Vector2f speed, EffectLook look, std::uint16_t depth, Vector2f radius, float life, std::uint8_t shade, float alpha,
			std::int32_t count, float delay = 0.0f, bool warm = false);
		// A ball of fire with ragged tongues that bursts and burns out at once
		void SpawnBurst(Vector2f pos, EffectLook look, std::uint16_t depth, float minReach, float maxReach, std::int32_t tongues, float life, float size);
		// Sparks thrown to all sides, speeds are per frame
		void SpawnBurstSparks(Vector2f pos, EffectLook look, std::uint16_t depth, std::int32_t count, float minSpeed, float maxSpeed, float life);
		// Flash of spikes to all sides
		void SpawnBurstStar(Vector2f pos, EffectLook look, std::uint16_t depth, std::int32_t spikes, float minLength, float maxLength, float width, float scale, float alpha);
		// Sparks with alpha below 1 are translucent instead of glowing
		void SpawnSparks(Vector2f pos, float angle, float spread, std::int32_t count, float minSpeed, float maxSpeed,
			float minLife, float maxLife, EffectLook look, std::uint16_t depth, float alpha = 1.0f);
		void AddPulse(Vector2f pos, float life, float intensity, float brightness, float radius, float ringSpeed = 0.0f);

		void UpdateEmitters(float timeMult);
		void UpdateParticles(float timeMult);
		void UpdateAttachments(float timeMult);
		void UpdateBodies(float timeMult);
		void ReleaseBodyPixel(Body& body, const BodyPixel& pixel, bool alreadyBurnt);
		void SpawnFlame(Vector2f pos, std::uint16_t depth);
		void SpawnEmber(Vector2f pos, std::uint16_t depth);
		void SpawnSmoke(Vector2f pos, std::uint16_t depth);
		// How bright the seam of a burning body is, it flares up with the ignition and dies down at the top
		static float GetSeamStrength(const Body& body);
		// Height of the seam in the cell of the frame
		static float GetSeamY(const Body& body);

		SmallVector<float, 0>& GetVertices(std::uint16_t depth, DrawMode mode, const Texture* texture = nullptr, std::int32_t paletteOffset = -1);
		void DrawParticles(const Rectf& cullRect);
		// A ball of fire cooling down the gradient of the look as its life runs out, in solid pixels
		void PutFirePuff(SmallVector<float, 0>& v, Vector2f pos, float lifeLeft, float size, float frac, EffectLook look);
		void DrawAttachments(const Rectf& cullRect);
		void DrawPlasma(const Attachment& a, std::uint32_t seed);
		void DrawFlashes(const Rectf& cullRect);
		void DrawStars(const Rectf& cullRect);
		void DrawBodies(const Rectf& cullRect);
		void EmitCommands(RenderQueue& renderQueue);
	};
}
