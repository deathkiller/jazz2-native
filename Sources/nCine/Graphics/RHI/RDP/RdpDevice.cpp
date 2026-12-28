#include "RdpDevice.h"
#include "RdpTileRecord.h"
#include "../../../Base/Algorithms.h"
#include "../../../Base/FrameStatistics.h"
#include "RdpBuffer.h"
#include "RdpShaderProgram.h"
#include "RdpRenderTarget.h"
#include "RdpTexture.h"
#include "../FixedFunctionPass.h"
#include "../LightingCombine.h"
#include "../../RenderResources.h"

#include "../../../../Main.h"
#include "../../../../Shaders/Generated/ShaderCompilerTypes.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <malloc.h>

#include <display.h>
#include <graphics.h>
#include <interrupt.h>
#include <n64sys.h>
#include <rdp.h>
#include <rspq.h>
#include <rdpq.h>
#include <rdpq_attach.h>
#include <rdpq_macros.h>
#include <rdpq_mode.h>
#include <rdpq_rect.h>
#include <rdpq_tex.h>
#include <rdpq_tri.h>
#include <surface.h>
#include <unistd.h>
#include <vi.h>

// What all the texture rectangle functions of rdpq end with, for a caller that has the words encoded already
extern "C" void __rdpq_texture_rectangle(std::uint32_t w0, std::uint32_t w1, std::uint32_t w2, std::uint32_t w3);

namespace nCine::RHI::RDP
{
	namespace
	{
		// The display surface the window backend brought up (the VI resamples it to the TV)
		constexpr std::int32_t ScreenWidth = 320;
		constexpr std::int32_t ScreenHeight = 240;

		// The DefaultSprite / DefaultBatchedSprites instance layout is a hard contract of the shader family
		// (std140 offsets within the InstanceBlock / each batched Instance) - identical to the software,
		// PowerVR and GE backends' decode (see SwDevice.cpp / PvrDevice.cpp / GuDevice.cpp)
		constexpr std::uint32_t kModelMatrixOffset = 0;
		constexpr std::uint32_t kColorOffset = 64;
		constexpr std::uint32_t kTexRectOffset = 80;
		constexpr std::uint32_t kSpriteSizeOffset = 96;
		constexpr std::uint32_t kPaletteOffsetOffset = 104;
		constexpr std::uint32_t kSpriteSizeNoTexOffset = 80;

		const float IdentityMatrix[16] = {
			1, 0, 0, 0,
			0, 1, 0, 0,
			0, 0, 1, 0,
			0, 0, 0, 1
		};

		// Column-major 4x4 multiply, out = a * b (matches the software device)
		void Mat4Mul(const float* DEATH_RESTRICT a, const float* DEATH_RESTRICT b, float* DEATH_RESTRICT out)
		{
			for (std::int32_t col = 0; col < 4; col++) {
				for (std::int32_t row = 0; row < 4; row++) {
					out[col * 4 + row] =
						a[0 * 4 + row] * b[col * 4 + 0] +
						a[1 * 4 + row] * b[col * 4 + 1] +
						a[2 * 4 + row] * b[col * 4 + 2] +
						a[3 * 4 + row] * b[col * 4 + 3];
				}
			}
		}

		// Both draw paths only ever transform points of the form (x, y, 0, 1), so just six of the sixteen
		// products of projection*view*model are ever read back
		struct Transform2D
		{
			float Xx, Xy;	// Column 0, rows 0 and 1
			float Yx, Yy;	// Column 1, rows 0 and 1
			float Tx, Ty;	// Column 3, rows 0 and 1
		};

		void Mat4MulTransform2D(const float* DEATH_RESTRICT pv, const float* DEATH_RESTRICT model, Transform2D& out)
		{
			out.Xx = pv[0] * model[0] + pv[4] * model[1] + pv[8] * model[2] + pv[12] * model[3];
			out.Xy = pv[1] * model[0] + pv[5] * model[1] + pv[9] * model[2] + pv[13] * model[3];
			out.Yx = pv[0] * model[4] + pv[4] * model[5] + pv[8] * model[6] + pv[12] * model[7];
			out.Yy = pv[1] * model[4] + pv[5] * model[5] + pv[9] * model[6] + pv[13] * model[7];
			out.Tx = pv[0] * model[12] + pv[4] * model[13] + pv[8] * model[14] + pv[12] * model[15];
			out.Ty = pv[1] * model[12] + pv[5] * model[13] + pv[9] * model[14] + pv[13] * model[15];
		}

		/** @brief Clamps a colour component into the 0..1 a hardware colour register can hold */
		inline float Saturate(float v)
		{
			return (v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v));
		}

		inline std::uint8_t QuantizeChannel(float v)
		{
			return std::uint8_t(Saturate(v) * 255.0f + 0.5f);
		}

		// 0xRRGGBBAA, the packing color_from_packed32() takes for the PRIM/ENV color registers
		inline std::uint32_t PackRgba(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a)
		{
			return (std::uint32_t(r) << 24) | (std::uint32_t(g) << 16) | (std::uint32_t(b) << 8) | std::uint32_t(a);
		}

		inline std::uint32_t PackColor(const float* rgba)
		{
			return PackRgba(QuantizeChannel(rgba[0]), QuantizeChannel(rgba[1]), QuantizeChannel(rgba[2]), QuantizeChannel(rgba[3]));
		}

		typedef std::uint32_t __attribute__((__may_alias__)) AliasedWord;

		/**
			@brief Whether two runs of @p Count floats hold the same bits

			What `std::memcmp` answers, without its call and the byte-at-a-time loop newlib's takes on this target - the
			dispatch compares the camera matrices on every draw and the colours of every warp band this way.
		*/
		template<std::int32_t Count>
		inline bool SameBits(const float* a, const float* b)
		{
			const AliasedWord* wa = reinterpret_cast<const AliasedWord*>(a);
			const AliasedWord* wb = reinterpret_cast<const AliasedWord*>(b);
			std::uint32_t diff = 0;
			for (std::int32_t i = 0; i < Count; i++) {
				diff |= (wa[i] ^ wb[i]);
			}
			return (diff == 0);
		}

		// ── Combiner / Blender Presets ───────────────────────────────────────────────────────────
		//
		// The color combiner computes (A-B)*C+D per cycle; the pass colour travels in the PRIM register
		// rather than per-vertex shade because TEXTURE_RECTANGLE - the fast path nearly everything takes -
		// carries no shade attribute at all. Only the gouraud strips (the iris soft edge, the warp's
		// horizon tint) use SHADE, through their own formulas below.

		// texel * colour - the default sprite modulate
		const rdpq_combiner_t CombModulate = RDPQ_COMBINER1((TEX0, 0, PRIM, 0), (TEX0, 0, PRIM, 0));
		// texel * colour + offset: the post-texture additive term of the actor state effects rides the
		// ENV register in the D slot
		const rdpq_combiner_t CombModulateOffset = RDPQ_COMBINER1((TEX0, 0, PRIM, ENV), (TEX0, 0, PRIM, 0));
		// Flat colour where the texture has alpha (masks, shadows, glows)
		const rdpq_combiner_t CombSilhouette = RDPQ_COMBINER1((0, 0, 0, PRIM), (TEX0, 0, PRIM, 0));
		// mix(texel, colour, colour.a) with an opaque result, in one cycle
		const rdpq_combiner_t CombTintMix = RDPQ_COMBINER1((PRIM, TEX0, PRIM_ALPHA, TEX0), (0, 0, 0, 1));
		/*
			The largest value a combiner cycle may compute, in the 0..1 scale of a colour register.

			The combiner's arithmetic is 9-bit and its output clamp covers only HALF of the overflow
			range. Measured on hardware with a doubling combiner over a flat PRIM (see the
			hardware note in the ApplyPassToState clamp): doubling 176..191 comes back as 255, i.e. a
			result between 1.0 and 1.5 saturates exactly as wanted - but doubling 192 and up comes back
			as ZERO. A result of 1.5 or more wraps to black, the same wrap the blender has (and the same
			one the published RGBA5551 overflow examples show, a blue of 396 reappearing as 140).

			So 1.5 is the hard ceiling of everything the combiner computes, and it is therefore also the
			largest gain a SATURATING multiply can carry on this hardware: within it the clamp does the
			saturating for us, past it the brightest texels of a sprite turn black one channel at a time
			and the sprite changes hue. Every arrangement below stays under it by construction, and the
			one that cannot - the split-multiplier gain, which asks for up to 3 - is clamped to it per
			channel in ApplyPassToState.

			The margin below 1.5 covers the combiner's own rounding: a gain of 1.49 packs the excess to
			PRIM 125, and a 255 texel comes out near 379, comfortably inside the clamping half.
		*/
		constexpr float MaxCombinerResult = 1.49f;

		/*
			texel * gain, a per-channel gain of 0..#MaxCombinerResult in ONE cycle:

				(PRIM - ENV) * TEX0 + TEX0  =  texel * (1 + PRIM - ENV)

			A channel with a gain above 1.0 puts the excess in PRIM and 0 in ENV, a channel below puts 0 in
			PRIM and the shortfall in ENV, so every channel gets its exact gain. The alpha is the plain
			modulate.

			This replaced a two-cycle combiner that halved the gain into PRIM and doubled the result in the
			second cycle. On hardware that one wedged the RDP (DP_STATUS 0x160, "stalled for RDRAM") in the
			middle of a batch of colorized glyphs on the first-run screen, several times over two months, and
			never in an emulator. Test ROMs settled it (2026-12): with the doubling folded into PRIM the game
			ran, while point sampling or moving tiles 2..6 out of the way still hung. The exact trigger
			inside two-cycle mode is unknown, so the renderer does not use two-cycle mode at all.
		*/
		const rdpq_combiner_t CombGain = RDPQ_COMBINER1((PRIM, ENV, TEX0, TEX0), (TEX0, 0, PRIM, 0));
		// Untextured flat colour (the no-texture sprite programs, the water tint bands)
		const rdpq_combiner_t CombFlat = RDPQ_COMBINER1((0, 0, 0, PRIM), (0, 0, 0, PRIM));
		// Untextured gouraud (shaded strips - a gradient has no texture to modulate)
		const rdpq_combiner_t CombShade = RDPQ_COMBINER1((0, 0, 0, SHADE), (0, 0, 0, SHADE));
		// TintMix over per-vertex colours (the warp folds its horizon tint into the band's own draw)
		const rdpq_combiner_t CombShadeTintMix = RDPQ_COMBINER1((SHADE, TEX0, SHADE_ALPHA, TEX0), (0, 0, 0, 1));
		// The lightmap combine: RGB 0 at the texture's alpha, under alpha-over blending - out = mem*(1-a),
		// i.e. a per-pixel multiply by the factor the alpha channel encodes (see the combine hook below)
		const rdpq_combiner_t CombLightmap = RDPQ_COMBINER1((0, 0, 0, 0), (0, 0, 0, TEX0));

		// Standard source-alpha over
		const rdpq_blender_t BlendAlphaOver = RDPQ_BLENDER((IN_RGB, IN_ALPHA, MEMORY_RGB, INV_MUX_ALPHA));
		/*
			An additive pass is deliberately given the SAME alpha-over formula rather than the additive one
			the other consoles use, because the RDP's blender does not saturate: libdragon documents its own
			RDPQ_BLENDER_ADDITIVE as "mostly broken" since a sum above 1.0 wraps back towards zero instead
			of clamping. That wrap is per channel and depends on what is already in the framebuffer, which
			is exactly what the menu's white selection glow looked like - green over some backgrounds, red
			over others, because whichever channels happened to overflow came back dark.

			Alpha-over is the closest formula the hardware can express that cannot wrap, and over a dark
			scene it is very close to the intent: for a source s at alpha a it gives dst*(1-a) + s*a against
			the additive dst + s*a, so at the low alphas glows actually use (0.2 in the shield and mask
			families) the two agree to within a*dst - a few percent of a dark destination - and where they
			part company, at high alpha over a bright destination, additive is the one that would have
			wrapped. The split-multiplier effects that really do need summing are unaffected: their passes
			are accumulated on the CPU and submitted as ONE draw (see EffectContext::SubmitQuad), so they
			never reach this formula at all.
		*/
		const rdpq_blender_t BlendAdditive = BlendAlphaOver;
	}

	/**
		@brief The whole RDP state one primitive is drawn under

		Derived once per draw from the material (texture, filter, blend) and then adjusted per pass by
		the effect (blend override, combiner preset). Consecutive primitives whose state matches reissue
		no mode commands (see ApplyDrawState), and consecutive primitives sampling the same TMEM window
		reload nothing (see UploadWindow) - so a tile run or a text run costs almost only its rectangles.

		At namespace scope rather than in the anonymous namespace because EffectContext names it in a
		member type and itself has to be externally visible (see the note there).
	*/
	struct DrawState
	{
		const surface_t* Texture = nullptr;		// nullptr = untextured
		std::uint32_t TextureVersion = 0;		// Content stamp of the sampled store (keys the TMEM window)
		const std::uint16_t* Tlut = nullptr;	// 256-entry RGBA5551 TLUT a CI8 store resolves through
		std::uint32_t TlutStamp = 0;			// Write stamp of the TLUT slot (keys the resident TLUT)
		rdpq_combiner_t Combiner = 0;			// One of the presets above; 0 never reaches the hardware
		rdpq_blender_t Blender = 0;
		bool BlendEnabled = false;
		std::int32_t Filter = FILTER_POINT;
		std::uint32_t PrimColor = 0xFFFFFFFFu;	// 0xRRGGBBAA
		std::uint32_t EnvColor = 0;
		std::uint8_t RepeatMaskS = 0;			// log2(texture width) when S wraps in hardware, 0 = clamped window
		std::uint8_t RepeatMaskT = 0;			// log2(texture height) when T wraps in hardware, 0 = clamped window
	};

	namespace
	{
		// ── Draw Statistics ──────────────────────────────────────────────────────────────────────
		//
		// Per-frame counters and section timers, logged twice a second when the switch is on - the only
		// practical way to see what actually reaches the RDP, since every submission goes out through the
		// rspq command queue and leaves no other trace. Everything below compiles away with the switch
		// off, which is how it ships (the same arrangement as the GU backend's statistics).
		//
		// The blit path's one-shot geometry line lives in SubmitTexturedRect under the same switch; it is
		// what verified that a 640x480 intro frame reaches the screen whole (src (0,0)-(640,480) ->
		// screen (0,0)-(320,240), scale 0.5) instead of clamped.
		//
		// What they measured on the main menu, for the next round: 117 ms per frame, of which 49 ms is
		// this dispatch (11 ms of that the TMEM upload helper) and 0.04 ms is waiting for a display
		// buffer - so the RDP is never starved for work, and rather more than half the frame is spent
		// outside the renderer entirely. 238 instances become 167 rectangles and ~120 triangles (the
		// rotating snowflakes cannot be rectangles) with 250 TMEM uploads of 187 KB, and no palette
		// conversion, bake or store rebuild happens at all.
		constexpr bool TraceDrawStatistics = false;
		// With the statistics on, the finished frame with this scene counter is written to the log as hex
		// ("FBDUMP:" lines, 320x240 RGBA16) - a pixel-exact look at what was drawn, decodable offline, for
		// the emulators whose window cannot be captured. 0 = never.
		constexpr std::uint32_t TraceDumpFramebufferAt = 0;
		struct FrameStats
		{
			std::uint32_t Dispatches, Instances, Rects, Triangles;
			std::uint32_t WindowUploads, WindowBytes, WindowHits, Blits, Banded, Strips;
			std::uint32_t TlutUploads, TlutConversions, TlutEvictWaits;
			std::uint32_t ModeChanges, PrimChanges, StoreRefreshes, BakeRebuilds, StoreWritebackBytes;
		};
		FrameStats stats;
		// Wall-clock cost of the frames since the last report, so a change is measured rather than inferred
		std::uint64_t traceFrameTicks = 0;
		std::uint32_t traceFrameCount = 0;
		std::uint32_t traceLastTicks = 0;
		// Where a frame's time actually goes: the CPU inside the draw dispatch, the CPU inside the TMEM
		// upload helper (a subset of it), and the CPU blocked in display_get() - which is the RDP and the
		// VI, not this code. Whatever the frame total exceeds their sum by belongs to the rest of the engine.
		std::uint32_t traceDispatchTicks = 0;
		std::uint32_t traceUploadTicks = 0;
		std::uint32_t traceDisplayTicks = 0;
		// Finer split of the dispatch: the rdpq rectangle calls themselves (which block when the RSP queue
		// is full, i.e. when the RDP is behind), the mode/state setters, and the whole tile-mesh path
		std::uint32_t traceRectTicks = 0;
		std::uint32_t traceStateTicks = 0;
		std::uint32_t traceTileMeshTicks = 0;
		std::uint32_t traceSpriteSetupTicks = 0;
		std::uint32_t traceSpriteFnTicks = 0;
		std::uint32_t traceSpriteLoopTicks = 0;

		/*
			The state the draw loops keep coming back to is kept together, in the part of the small data that starts
			the zero-initialized data. It takes one stretch of the data cache there, and the stack of the dispatch
			gets another one (see ChooseDispatchStackPlace()). The section holds no initial values, what has to start
			as something else than zero is set in InitializeRdp().
		*/
#define RDP_DISPATCH_STATE __attribute__((section(".sbss")))

		RDP_DISPATCH_STATE DrawState appliedState = { nullptr, 0, nullptr, 0, 0, 0, false, FILTER_POINT, 0, 0, 0, 0 };
		RDP_DISPATCH_STATE bool appliedStateValid = false;
		RDP_DISPATCH_STATE bool appliedBlendOn = false;
		RDP_DISPATCH_STATE bool appliedAlphaCompare = false;
		// Whether the base render mode (set_mode_standard + the 2D defaults) has to be re-issued before
		// the incremental mode setters can be trusted again (after attach, clear, present)
		RDP_DISPATCH_STATE bool modeBaseDirty = false;
		// Whether the RDP is attached to a render target rather than the screen, which is where the coverage
		// written by every pixel is read back (see ApplyDrawState)
		RDP_DISPATCH_STATE bool drawingToTarget = false;

		void InvalidateAppliedState()
		{
			appliedStateValid = false;
			modeBaseDirty = true;
		}

		void ApplyDrawState(const DrawState& state)
		{
			const std::uint32_t stateStart = (TraceDrawStatistics ? std::uint32_t(get_ticks()) : 0);
			struct StateTimer {
				std::uint32_t Start;
				~StateTimer() { if (TraceDrawStatistics) { traceStateTicks += std::uint32_t(get_ticks()) - Start; } }
			} stateTimer{stateStart};
			if (modeBaseDirty) {
				// Standard mode with the 2D defaults: no antialiasing (painter's-order blending wants no
				// coverage math), no perspective correction (all coordinates are screen space, W = 1)
				rdpq_set_mode_standard();
				rdpq_mode_persp(false);
				rdpq_mode_antialias(AA_NONE);
				modeBaseDirty = false;
				appliedStateValid = false;
			}
			if (!appliedStateValid || appliedState.Combiner != state.Combiner) {
				rdpq_mode_combiner(state.Combiner);
				if (TraceDrawStatistics) { stats.ModeChanges++; }
			}
			// A paletted texel resolves through an RGBA16 TLUT, whose alpha is ONE BIT: with the plain
			// modulate combiner at full primitive alpha the pixel is either fully there or fully absent, and
			// alpha-over blending degenerates to a cutout. The blender does a framebuffer READ per pixel
			// for that (the RDRAM round trip is what bounds the fill rate); alpha compare rejects the
			// transparent texels without reading anything and writes the rest straight through - the same
			// image, at a fraction of the RDP time. Point sampling only: a bilinear tap yields fractional
			// alpha at the edges, which blending renders softly and a threshold would harden.
			const bool cutout = state.BlendEnabled && state.Blender == BlendAlphaOver && state.Tlut != nullptr &&
				state.Filter == FILTER_POINT && state.Combiner == CombModulate && (state.PrimColor & 0xFF) == 0xFF;
			const bool blendOn = state.BlendEnabled && !cutout;
			if (!appliedStateValid || appliedBlendOn != blendOn || (blendOn && appliedState.Blender != state.Blender)) {
				rdpq_mode_blender(blendOn ? state.Blender : 0);
				appliedBlendOn = blendOn;
			}
			// A blended draw rejects its fully transparent texels as well, although blending alone would leave the
			// colour under them unchanged: the pixel would still be WRITTEN, and every write stores the pixel's
			// coverage - which in an RGBA16 surface is its alpha bit. The video output ignores it (the display
			// resamples without anti-aliasing), but a render target drawn with its alpha afterwards came out with
			// every glyph cell of the performance overlay solid, its transparent texels turned into the clear
			// colour, whenever the text went out on anything but the cutout path (colorized text goes out on the
			// gain combiner). The threshold rejects only an alpha of exactly zero, so soft edges still blend.
			// A two-cycle draw keeps it only where that coverage is read back, in a render target: the hardware
			// evaluates alpha compare a pixel off in two-cycle mode (libdragon's validator reports it on every
			// such draw), and on the screen that would shift an edge of every colorized glyph for nothing.
			const bool twoCycle = ((state.Combiner & RDPQ_COMBINER_2PASS) != 0);
			const bool alphaCompare = (cutout || (blendOn && (!twoCycle || drawingToTarget)));
			if (!appliedStateValid || appliedAlphaCompare != alphaCompare) {
				rdpq_mode_alphacompare(alphaCompare ? 1 : 0);
				appliedAlphaCompare = alphaCompare;
			}
			if (!appliedStateValid || appliedState.Filter != state.Filter) {
				rdpq_mode_filter(rdpq_filter_t(state.Filter));
			}
			if (!appliedStateValid || (appliedState.Tlut != nullptr) != (state.Tlut != nullptr)) {
				rdpq_mode_tlut(state.Tlut != nullptr ? TLUT_RGBA16 : TLUT_NONE);
			}
			if (!appliedStateValid || appliedState.PrimColor != state.PrimColor) {
				rdpq_set_prim_color(color_from_packed32(state.PrimColor));
				if (TraceDrawStatistics) { stats.PrimChanges++; }
			}
			if (!appliedStateValid || appliedState.EnvColor != state.EnvColor) {
				rdpq_set_env_color(color_from_packed32(state.EnvColor));
			}
			appliedState = state;
			appliedStateValid = true;
		}

		// ── TMEM Window Management ───────────────────────────────────────────────────────────────
		//
		// The RDP samples only out of TMEM: 4 KB, of which CI8 texels may use only the lower 2 KB (the
		// upper half holds the TLUT). Every textured primitive is preceded by an upload of the texel
		// window it samples, deduplicated against what is already resident - a whole tile-layer run of
		// the same tile, or a text run out of one glyph's neighbourhood, reloads nothing.

		struct TmemWindow
		{
			const void* Buffer = nullptr;
			std::uint32_t Version = 0;
			std::int32_t S0 = 0, T0 = 0, S1 = 0, T1 = 0;
			std::uint8_t MaskS = 0, MaskT = 0;
			std::int32_t Stride = 0;		// Row stride it was loaded with - the warp loads every other row through a doubled one
			std::int32_t Bytes = 0;			// TMEM footprint (whether the upper half was touched)
			bool Valid = false;
		};
		RDP_DISPATCH_STATE TmemWindow tmemWindow;
		// The scissor rect last programmed, in raster pixels of the current target
		RDP_DISPATCH_STATE std::int32_t appliedScissor[4] = {};
		/*
			TMEM is DOUBLE-BUFFERED for the windows that make up nearly every frame: the texel half of TMEM
			(the upper half holds the TLUT) is split into two 1 KB slots, each paired with its own tile
			descriptor (slot 0 <-> TILE0, slot 1 <-> TILE1), and consecutive uploads alternate between them.

			Why: every LOAD_TILE into TMEM that the PREVIOUS primitive is still reading has to be preceded by
			a SYNC_LOAD, and every SET_TILE / SET_TILE_SIZE of a descriptor the previous primitive used by a
			SYNC_TILE. Both make the RDP drain its pipeline - on the order of the previous rectangle's whole
			fill time - and libdragon's autosync inserted both before EVERY one of the ~130 tile uploads a
			level frame makes, because it tracks TMEM as a single resource. With the frame's RDP time
			measured at the full frame length, that stall chain, not the CPU, was what set the frame rate.
			With alternation the slot and the descriptor being written were last read two primitives ago,
			which the pipeline has long finished, so neither sync is needed (the classic N64 arrangement).

			A window wider than a slot (a direct-colour sprite window up to 4 KB, the warp bands) loads at
			offset 0 over both slots with explicit syncs, and the upload after it syncs as well, because it
			cannot know which half that wide primitive read. The 32x32 CI8 tile - 1 KB exactly - and most
			sprite and glyph windows fit a slot.

			The two autosync classes are therefore turned OFF for the whole session (see InitializeRdp) and
			issued by hand here; SYNC_PIPE stays automatic. Anything that programs TMEM behind this code's
			back - the TLUT upload and the blitter - is bracketed accordingly.
		*/
		constexpr std::int32_t TmemSlotBytes = 1024;
		// Debugging aid: false loads every window at offset 0 behind explicit syncs, as before the slots
		constexpr bool TmemDoubleBuffer = true;
		struct TmemSlot
		{
			tex_format_t Fmt = FMT_NONE;
			std::int32_t Pitch = 0;
			std::int32_t Addr = 0;
			std::uint8_t MaskS = 0, MaskT = 0;
			bool Configured = false;
		};
		RDP_DISPATCH_STATE TmemSlot tmemSlots[2];
		RDP_DISPATCH_STATE std::int32_t tmemCurrentSlot = 0;	// Slot (and tile) the resident window sits in; the next upload takes the other
		RDP_DISPATCH_STATE bool tmemNeedsSync = false;			// The next load has to SYNC_LOAD/SYNC_TILE (a wide load, a blit or an attach preceded it)
		// The last SET_TEXTURE_IMAGE, by VALUE. Not by surface pointer: a surface_t lives inside its
		// RdpTexture and the texel store is heap memory, so a texture loaded after another was freed can
		// sit at the very same addresses with a different width, format or stride - which happened
		// every time a deferred sheet came in mid-level, and turned every later draw of it into garbage
		// (the HUD digits and the player's sprite were the visible victims)
		RDP_DISPATCH_STATE const void* tmemImageBuffer = nullptr;
		RDP_DISPATCH_STATE tex_format_t tmemImageFmt = FMT_NONE;
		RDP_DISPATCH_STATE std::int32_t tmemImageWidth = 0;
		RDP_DISPATCH_STATE std::int32_t tmemImageHeight = 0;
		RDP_DISPATCH_STATE std::int32_t tmemImageStride = 0;
		// The libdragon loader kept for the formats the slot path does not handle (4 bpp, 32 bpp)
		tex_loader_t tmemLoader;
		const surface_t* tmemLoaderSurface = nullptr;
		RDP_DISPATCH_STATE const std::uint16_t* tmemTlut = nullptr;
		RDP_DISPATCH_STATE std::uint32_t tmemTlutStamp = 0;
		// Triangle formats sampling through TILE0 / TILE1 (libdragon's presets are TILE0 only)
		RDP_DISPATCH_STATE rdpq_trifmt_t triFmtTex[2] = {};
		RDP_DISPATCH_STATE rdpq_trifmt_t triFmtShadeTex[2] = {};

		inline rdpq_tile_t CurrentTile()
		{
			return rdpq_tile_t(tmemCurrentSlot);
		}

		inline void InvalidateTmemWindow()
		{
			tmemWindow.Valid = false;
			tmemTlut = nullptr;
			tmemLoaderSurface = nullptr;
			tmemImageBuffer = nullptr;
			tmemSlots[0].Configured = false;
			tmemSlots[1].Configured = false;
			tmemNeedsSync = true;
		}

		inline std::int32_t TmemBudget(tex_format_t fmt)
		{
			// The formats that may use only half of TMEM, matching libdragon's own table: the paletted
			// ones because the palette occupies the upper half, RGBA32 and YUV16 because their texels are
			// split across both halves
			return (fmt == FMT_CI8 || fmt == FMT_CI4 || fmt == FMT_RGBA32 || fmt == FMT_YUV16 ? 2048 : 4096);
		}

		// TMEM rows are whole 64-bit words. This is deliberately the SAME expression libdragon's uploader
		// computes and asserts on, so a window this accepts is one it will load: anything more
		// conservative rejects windows that in fact fit, and rejecting them is expensive. An earlier
		// version padded the width by 8 texels for safety, which inflated a 256-wide RGBA16 row from 512
		// to 528 bytes - and the textured-background warp's widest band is exactly 256x8, exactly 4096
		// bytes, exactly the budget. Those 16 bytes of caution sent every band down the subdivision path
		// below and took the menu frame from 120 triangles and 187 KB of uploads to 880 and 1.86 MB.
		inline std::int32_t TmemPitch(tex_format_t fmt, std::int32_t widthTexels)
		{
			return (std::int32_t(TEX_FORMAT_PIX2BYTES(fmt, widthTexels)) + 7) & ~7;
		}

		/**
			@brief Rounds the first texel of a window down to an 8-byte boundary of its row

			LOAD_TILE fetches every row of a window from RDRAM as a transfer of its own, starting at that row of
			the texture plus the window's first texel. A transfer that starts in the lower half of a 16-byte line
			(byte 1 to 7) and runs for ~58 bytes or more can crash the RDP - libdragon's validator knows the
			hazard ("loading pixels from a misaligned texture image"), but checks it only at the texture's base
			address, which RdpTexture always aligns, so windows that start mid-row passed it unseen. The main
			menu's spinning carrot did it on most frames: three of its four columns start 58, 116 and 174 bytes
			into the rows of a 116-texel RGBA16 sheet, so every other row's 58-byte transfer began 2, 4 or 6
			bytes into a line. Strides are whole multiples of 8 bytes (RdpTexture's row alignment, and the
			render targets' and the lightmap's), so starting a window on an aligned texel starts every row of it
			on one. The texture coordinates of the primitives stay as they are - the tile descriptor takes the
			window's origin, so a window that starts earlier only holds a few more texels.
		*/
		inline std::int32_t AlignWindowStart(tex_format_t fmt, std::int32_t s0)
		{
			// A word holds a power of two of texels and a window never starts left of the surface (every caller
			// clamps it into it first), so this is a mask - written as `s0 % texelsPerWord` it was an integer
			// division, ~40 cycles on this CPU, for every window of every tile and sprite of a frame
			const std::int32_t texelsPerWord = 64 / TEX_FORMAT_BITDEPTH(fmt);
			return s0 & ~(texelsPerWord - 1);
		}

		/**
			@brief Rounds a coordinate to the RDP's fixed-point grid of @p steps positions per unit

			rdpq converts a rectangle's coordinates by TRUNCATION - screen positions to 10.2, texel coordinates to
			10.5 - and derives the per-pixel texel steps from the truncated corners. A whole texel coordinate that
			float arithmetic left a hair short therefore loses a full step: a sprite frame's bottom edge computed
			as (height + top) / sheetHeight * sheetHeight came out 114.99999 instead of 115, which made DtDy
			1023/1024 instead of 1.0, and every row after the first sampled the texel row above its own - the
			frame drew a pixel lower, its top row doubled and its bottom row gone. A sheet whose height is a power
			of two keeps those quotients exact, which is all that hid it before the sheets were stored at their
			exact size. Rounded to the grid first, whole values are exact and a genuinely fractional one moves by
			at most half a step, below anything the hardware resolves.
		*/
		inline float SnapToFixedPoint(float value, float steps)
		{
			// std::round is an out-of-line libm call on this target, and the coordinates are far inside int32
			const float scaled = value * steps;
			return float(std::int32_t(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f)) / steps;
		}

		// log2 of a power-of-two texture extent (the tile descriptor's wrap mask), 0 for any other size
		inline std::uint8_t WrapMask(std::int32_t extent)
		{
			if (extent <= 1 || (extent & (extent - 1)) != 0) {
				return 0;
			}
			std::uint8_t mask = 0;
			while ((1 << mask) < extent) { mask++; }
			return mask;
		}

		inline bool WindowFits(const surface_t* surf, std::int32_t s0, std::int32_t t0, std::int32_t s1, std::int32_t t1)
		{
			// Measured the way UploadWindow() loads it, from the aligned first texel
			const tex_format_t fmt = surface_get_format(surf);
			return TmemPitch(fmt, s1 - AlignWindowStart(fmt, s0)) * (t1 - t0) <= TmemBudget(fmt);
		}

		/**
			@brief Clamps a texel window into the surface, guarding it by a texel only where that is needed

			A bilinear tap at the edge of the sampled span reads the neighbouring texel, so a filtered
			window is widened by one on each side. A point-sampled one is NOT: the guard would be two
			extra rows and columns that nothing reads, which is both wasted upload and - because TMEM
			budgets are counted in whole rows - occasionally the difference between fitting and not. It
			was exactly that: the textured-background warp's widest band samples 256x6 of a 256x256
			surface where TMEM holds seven rows, and the guard pushed it to eight and clamped it.
		*/
		void ClampWindow(const surface_t* surf, std::int32_t& s0, std::int32_t& t0, std::int32_t& s1, std::int32_t& t1,
			bool bilinear)
		{
			const std::int32_t guard = (bilinear ? 1 : 0);
			s0 = std::max<std::int32_t>(s0 - guard, 0);
			t0 = std::max<std::int32_t>(t0 - guard, 0);
			s1 = std::min<std::int32_t>(s1 + guard, surf->width);
			t1 = std::min<std::int32_t>(t1 + guard, surf->height);
			if (s1 <= s0) {
				s1 = std::min<std::int32_t>(s0 + 1, surf->width);
				s0 = s1 - 1;
			}
			if (t1 <= t0) {
				t1 = std::min<std::int32_t>(t0 + 1, surf->height);
				t0 = t1 - 1;
			}
		}

		/*
			Two things about TMEM uploads were MEASURED rather than assumed, because both plausible
			policies are wrong in opposite directions.

			Windows are uploaded EXACTLY as sampled. Widening them - to the surface's full width, which is
			the only shape libdragon can load with a single LOAD_BLOCK command instead of a per-row
			LOAD_TILE walk, or to a 16-texel grid so neighbours could share one resident window - was
			implemented and measured twice, and both lost: in the menu frame the grid turned 301
			primitives into 244 uploads of 297 KB (1.2 KB each, five times a glyph's own footprint) at an
			unchanged one-third hit rate, and full-width bands were worse still, 473 KB across 295 uploads
			with 84 rectangles newly split, costing 12 ms a frame. The menu's atlases are wide, so a band
			buys a single command and pays for it in rows: a 256-wide CI8 atlas holds only 8 rows of a
			2 KB budget, less than one glyph is tall. What DOES hit is the identical-window case - a
			sprite drawn many times over, which is most of what a frame repeats - and that needs no
			widening at all.

			A window too big for TMEM is cut into HORIZONTAL bands, though, rather than halved on its
			longer axis. Both terminate, but square pieces are the worst possible shape: none of them
			spans the surface's stride, so every one takes the slow per-row path, and the cinematics'
			full-screen video quad came out as 256 pieces and 256 uploads. Cutting only along T keeps each
			piece as wide as it already was - for a quad sampling a whole texture that is the full stride,
			so the fast single-command path applies - and needs only as many pieces as TMEM has rows for,
			which takes the same quad to ~40.
		*/

		// Loads the window (and the pass's TLUT) into TMEM unless each is already resident - the two
		// halves of TMEM are tracked independently, so a glyph run reloads windows but not the palette.
		// Texture coordinates keep addressing the ORIGINAL surface space afterwards - rdpq folds the
		// window origin into the tile descriptor.
		/** @brief Loads the pass's palette into the upper half of TMEM unless it is already resident */
		void EnsureTlutResident(const DrawState& state)
		{
			if (state.Tlut != nullptr && (tmemTlut != state.Tlut || tmemTlutStamp != state.TlutStamp)) {
				// The previous primitive may still be resolving through the TLUT being replaced (autosync
				// would have said so; it is off for loads, see the TMEM note)
				rdpq_sync_load();
				rdpq_tex_upload_tlut(const_cast<std::uint16_t*>(state.Tlut), 0, 256);
				if (TraceDrawStatistics) { stats.TlutUploads++; }
				tmemTlut = state.Tlut;
				tmemTlutStamp = state.TlutStamp;
				// The TLUT loader points SET_TEXTURE_IMAGE at the palette, so the image the window cache
				// believes is current is not any more: without this, the next window of the same sheet
				// skipped the SET_TEXTURE_IMAGE and LOAD_TILE fetched palette memory - sprites vanished or
				// turned into garbage whenever two palettes alternated between draws (a spawned bird's
				// sheets against the player's, the HUD's font against both)
				tmemImageBuffer = nullptr;
				// The TLUT fills the whole upper 2 KB, evicting the tail of any resident window that
				// reached into it
				if (tmemWindow.Valid && tmemWindow.Bytes > 2048) {
					tmemWindow.Valid = false;
				}
			}
		}

		void UploadWindow(const DrawState& state, std::int32_t s0, std::int32_t t0, std::int32_t s1, std::int32_t t1)
		{
			const std::uint32_t uploadStart = (TraceDrawStatistics ? std::uint32_t(get_ticks()) : 0);
			EnsureTlutResident(state);
			if (state.RepeatMaskS != 0) {
				// Wrapping along S: the window is the full row (the whole power-of-two width) and the
				// tile descriptor masks the coordinate, so anything the primitive samples lands in it
				s0 = 0;
				s1 = state.Texture->width;
			}
			if (state.RepeatMaskT != 0) {
				// The same along T: every row of the (power-of-two high) texture is resident
				t0 = 0;
				t1 = state.Texture->height;
			}
			const tex_format_t fmt = surface_get_format(state.Texture);
			// Every row the load fetches has to start on an aligned texel (see AlignWindowStart)
			s0 = AlignWindowStart(fmt, s0);
			if (tmemWindow.Valid && tmemWindow.Buffer == state.Texture->buffer && tmemWindow.Version == state.TextureVersion &&
				tmemWindow.S0 == s0 && tmemWindow.T0 == t0 && tmemWindow.S1 == s1 && tmemWindow.T1 == t1 &&
				tmemWindow.Stride == state.Texture->stride &&
				tmemWindow.MaskS == state.RepeatMaskS && tmemWindow.MaskT == state.RepeatMaskT) {
				if (TraceDrawStatistics) { stats.WindowHits++; traceUploadTicks += std::uint32_t(get_ticks()) - uploadStart; }
				return;
			}
			const std::int32_t pitch = TmemPitch(fmt, s1 - s0);
			const std::int32_t bytes = pitch * (t1 - t0);
			const std::int32_t bpp = TEX_FORMAT_BITDEPTH(fmt);
			if (bpp == 8 || bpp == 16) {
				// A window that fits a slot goes into the slot the resident window is NOT in; a wider one
				// takes the whole texel area from offset 0 and has to wait for the pipeline
				const bool wide = (bytes > TmemSlotBytes || !TmemDoubleBuffer);
				const std::int32_t slot = (wide ? 0 : (tmemCurrentSlot ^ 1));
				const std::int32_t addr = (wide ? 0 : slot * TmemSlotBytes);
				if (wide || tmemNeedsSync) {
					rdpq_sync_load();
					rdpq_sync_tile();
				}
				if (tmemImageBuffer != state.Texture->buffer || tmemImageFmt != fmt || tmemImageWidth != state.Texture->width ||
					tmemImageHeight != state.Texture->height || tmemImageStride != state.Texture->stride) {
					rdpq_set_texture_image(state.Texture);
					tmemImageBuffer = state.Texture->buffer;
					tmemImageFmt = fmt;
					tmemImageWidth = state.Texture->width;
					tmemImageHeight = state.Texture->height;
					tmemImageStride = state.Texture->stride;
				}
				TmemSlot& cfg = tmemSlots[slot];
				if (!cfg.Configured || cfg.Fmt != fmt || cfg.Pitch != pitch || cfg.Addr != addr ||
					cfg.MaskS != state.RepeatMaskS || cfg.MaskT != state.RepeatMaskT) {
					if (state.RepeatMaskS != 0 || state.RepeatMaskT != 0) {
						rdpq_tileparms_t parms = {};
						parms.s.mask = state.RepeatMaskS;
						parms.t.mask = state.RepeatMaskT;
						rdpq_set_tile(rdpq_tile_t(slot), fmt, addr, std::uint16_t(pitch), &parms);
					} else {
						rdpq_set_tile(rdpq_tile_t(slot), fmt, addr, std::uint16_t(pitch), nullptr);
					}
					cfg.Fmt = fmt;
					cfg.Pitch = pitch;
					cfg.Addr = addr;
					cfg.MaskS = state.RepeatMaskS;
					cfg.MaskT = state.RepeatMaskT;
					cfg.Configured = true;
				}
				// LOAD_TILE also records the loaded extents in the tile descriptor it loads through - the SL/TL
				// SH/TH a SET_TILE_SIZE would write - and the slot's tile is the very one the primitives draw
				// with, so the load alone leaves the descriptor as they need it. The SET_TILE_SIZE that used to
				// follow wrote the same values again, one more command (and autosync check) per upload.
				rdpq_load_tile(rdpq_tile_t(slot), std::uint16_t(s0), std::uint16_t(t0), std::uint16_t(s1), std::uint16_t(t1));
				tmemCurrentSlot = slot;
				// A wide window clobbered the other slot too; whichever half the primitives drawn with it
				// read, the next load over it has to wait for them
				tmemNeedsSync = wide;
				tmemLoaderSurface = nullptr;
			} else {
				// 4 bpp / 32 bpp: libdragon's loader knows their TMEM layouts; synced by hand like a wide
				// load, and re-initialized every time (rare formats, and a loader cached by surface pointer
				// would have the same identity problem as the image cache above)
				rdpq_sync_load();
				rdpq_sync_tile();
				tmemLoader = tex_loader_init(TILE0, state.Texture);
				tex_loader_set_tmem_addr(&tmemLoader, 0);
				tex_loader_load(&tmemLoader, s0, t0, s1, t1);
				tmemCurrentSlot = 0;
				// The loader programs TILE0 for the draw and, for a 4 bpp or a whole-row (LOAD_BLOCK) upload, the tile
				// after it (TILE1, the other slot) as the one it loads through
				tmemSlots[0].Configured = false;
				tmemSlots[1].Configured = false;
				tmemImageBuffer = nullptr;
				tmemNeedsSync = true;
			}
			if (TraceDrawStatistics) {
				stats.WindowUploads++;
				stats.WindowBytes += std::uint32_t(bytes);
			}
			tmemWindow.Buffer = state.Texture->buffer;
			tmemWindow.Version = state.TextureVersion;
			tmemWindow.S0 = s0;
			tmemWindow.T0 = t0;
			tmemWindow.S1 = s1;
			tmemWindow.T1 = t1;
			tmemWindow.Stride = state.Texture->stride;
			tmemWindow.MaskS = state.RepeatMaskS;
			tmemWindow.MaskT = state.RepeatMaskT;
			tmemWindow.Bytes = bytes;
			tmemWindow.Valid = true;
			// A direct-color window bigger than 2 KB reached into the upper half of TMEM and overwrote
			// the resident TLUT there (CI8 windows never can - their budget is the lower half). This is
			// what garbled the CI8 font glyphs between the warp bands' big windows when it went untracked.
			if (tmemWindow.Bytes > 2048) {
				tmemTlut = nullptr;
			}
			if (TraceDrawStatistics) { traceUploadTicks += std::uint32_t(get_ticks()) - uploadStart; }
		}

		/**
			@brief Whether windows of the given pitch and size can be loaded with LoadNextWindow() from now on

			The texture has to be the one the loads read from, both slots have to be set up the way UploadWindow() does it
			for such a window, and there must be nothing the load would have to wait for. The palette is not checked, it has
			to be the one of the last UploadWindow().
		*/
		bool AreSlotsReady(const DrawState& state, std::int32_t pitch, std::int32_t bytes)
		{
			const surface_t* surface = state.Texture;
			const tex_format_t fmt = surface_get_format(surface);
			if (!TmemDoubleBuffer || tmemNeedsSync || bytes > TmemSlotBytes || state.RepeatMaskS != 0 || state.RepeatMaskT != 0 ||
				!tmemWindow.Valid || tmemWindow.Buffer != surface->buffer || tmemWindow.Version != state.TextureVersion || tmemWindow.Bytes != bytes ||
				tmemImageBuffer != surface->buffer || tmemImageFmt != fmt || tmemImageWidth != surface->width ||
				tmemImageHeight != surface->height || tmemImageStride != surface->stride) {
				return false;
			}
			for (std::int32_t i = 0; i < 2; i++) {
				const TmemSlot& cfg = tmemSlots[i];
				if (!cfg.Configured || cfg.Fmt != fmt || cfg.Pitch != pitch || cfg.Addr != i * TmemSlotBytes || cfg.MaskS != 0 || cfg.MaskT != 0) {
					return false;
				}
			}
			return true;
		}

		/** @brief Loads another window of the same texture and size as the resident one, only if AreSlotsReady() */
		inline void LoadNextWindow(std::int32_t s0, std::int32_t t0, std::int32_t s1, std::int32_t t1)
		{
			const std::uint32_t uploadStart = (TraceDrawStatistics ? std::uint32_t(get_ticks()) : 0);
			const std::int32_t slot = tmemCurrentSlot ^ 1;
			rdpq_load_tile(rdpq_tile_t(slot), std::uint16_t(s0), std::uint16_t(t0), std::uint16_t(s1), std::uint16_t(t1));
			tmemCurrentSlot = slot;
			tmemWindow.S0 = s0;
			tmemWindow.T0 = t0;
			tmemWindow.S1 = s1;
			tmemWindow.T1 = t1;
			if (TraceDrawStatistics) {
				stats.WindowBytes += std::uint32_t(tmemWindow.Bytes);
				stats.WindowUploads++;
				traceUploadTicks += std::uint32_t(get_ticks()) - uploadStart;
			}
		}

		// ── Primitive Submission ─────────────────────────────────────────────────────────────────

		bool warnedOversizedTriangle = false;

		/**
			@brief One axis-aligned textured rectangle

			A window that fits TMEM is uploaded and drawn directly, which is the overwhelmingly common
			case and the one the residency cache serves. A window too big for TMEM - a full-screen
			cinematic frame is 640x480 CI8, whose 648-byte rows leave room for THREE of them in the 2 KB
			a paletted texture may use - is handed to libdragon's blitter instead of being cut up here.
			@ref rdpq_tex_blit tiles a surface of any size into TMEM-sized chunks itself, choosing the
			single-command LOAD_BLOCK path wherever the stride allows it, and it gets the sub-texel edges
			between chunks right.

			The recursive splitter this replaces could not express the case at all: it cut the rectangle in
			screen space and re-derived each piece's window from the interpolated coordinates, but @ref
			ClampWindow widens every window by a texel on each side for the bilinear taps, so a piece's
			window never shrank below THREE rows however deep the recursion went. With exactly three rows
			of headroom the comparison sat on the boundary, the pieces that rounded to four rows kept
			splitting, and the ones that never got under the limit reached the depth guard and drew
			clamped - the whole lower part of every intro frame sampling the last rows it had loaded.
		*/
		void SubmitTexturedRect(const DrawState& state, float x0, float y0, float x1, float y1,
			float s0, float t0, float s1, float t1)
		{
			// On the hardware's own grid before anything is derived from them (see SnapToFixedPoint), so the
			// window below and the rectangle rdpq encodes are computed from the very same values
			x0 = SnapToFixedPoint(x0, 4.0f);
			y0 = SnapToFixedPoint(y0, 4.0f);
			x1 = SnapToFixedPoint(x1, 4.0f);
			y1 = SnapToFixedPoint(y1, 4.0f);
			s0 = SnapToFixedPoint(s0, 32.0f);
			t0 = SnapToFixedPoint(t0, 32.0f);
			s1 = SnapToFixedPoint(s1, 32.0f);
			t1 = SnapToFixedPoint(t1, 32.0f);
			if (x1 - x0 < 0.01f || y1 - y0 < 0.01f) {
				return;
			}
			// floor/ceil by truncation with a correction: `std::floor` and `std::ceil` are out-of-line libm
			// calls on this target (no floor instruction), four of them per rectangle, and texel
			// coordinates are far inside the int32 range
			const float minS = std::min(s0, s1), maxS = std::max(s0, s1);
			const float minT = std::min(t0, t1), maxT = std::max(t0, t1);
			std::int32_t winS0 = std::int32_t(minS), winT0 = std::int32_t(minT);
			std::int32_t winS1 = std::int32_t(maxS), winT1 = std::int32_t(maxT);
			if (float(winS0) > minS) { winS0--; }
			if (float(winT0) > minT) { winT0--; }
			if (float(winS1) < maxS) { winS1++; }
			if (float(winT1) < maxT) { winT1++; }
			ClampWindow(state.Texture, winS0, winT0, winS1, winT1, state.Filter == FILTER_BILINEAR);

			if (!WindowFits(state.Texture, winS0, winT0, winS1, winT1)) {
				/*
					A point-sampled window whose ROWS fit TMEM but not all at once - which is most of the
					game's sprites: a 48x56 CI8 player frame is 2.6 KB against the 2 KB a paletted texture
					may use - is drawn as bands of rows, each through the same slot machinery as a window
					that fits (one LOAD_TILE and one rectangle per band), with the rectangle's own texel-to-
					screen mapping cut at the band edges. The blitter below did the same job with its own
					per-chunk float setup, tile programming and the autosync it needs switched back on, at
					100-200 us per sprite on this CPU against ~40 us here; it keeps the cases this cannot
					take: rows wider than the budget (the cinematic frames) and bilinear windows, whose taps
					would sample across the band edge.
				*/
				const tex_format_t bandFmt = surface_get_format(state.Texture);
				const std::int32_t bandPitch = TmemPitch(bandFmt, winS1 - AlignWindowStart(bandFmt, winS0));
				const std::int32_t bandBpp = TEX_FORMAT_BITDEPTH(bandFmt);
				if (state.Filter == FILTER_POINT && (bandBpp == 8 || bandBpp == 16) && bandPitch <= TmemBudget(bandFmt) &&
					winT1 > winT0 && std::abs(t1 - t0) > 0.01f) {
					ApplyDrawState(state);
					if (TraceDrawStatistics) { stats.Banded++; }
					const std::int32_t rowsPerBand = TmemBudget(bandFmt) / bandPitch;
					const float dyPerTexel = (y1 - y0) / (t1 - t0);		// negative for a vertically mirrored sprite
					const float dtPerPixel = 1.0f / dyPerTexel;
					for (std::int32_t bandT0 = winT0; bandT0 < winT1; bandT0 += rowsPerBand) {
						const std::int32_t bandT1 = std::min(winT1, bandT0 + rowsPerBand);
						const float ya = y0 + (float(bandT0) - t0) * dyPerTexel;
						const float yb = y0 + (float(bandT1) - t0) * dyPerTexel;
						const float lo = std::max(std::min(ya, yb), y0), hi = std::min(std::max(ya, yb), y1);
						if (hi - lo < 0.01f) {
							continue;
						}
						// The band's screen rows share their edges with the neighbouring bands' (the same
						// values, cut from the same mapping), so the RDP's row rule leaves neither a gap nor
						// an overlap between them
						const float tLo = t0 + (lo - y0) * dtPerPixel, tHi = t0 + (hi - y0) * dtPerPixel;
						UploadWindow(state, winS0, bandT0, winS1, bandT1);
						rdpq_texture_rectangle_scaled(CurrentTile(), x0, lo, x1, hi, s0, tLo, s1, tHi);
						if (TraceDrawStatistics) { stats.Rects++; }
					}
					return;
				}
				ApplyDrawState(state);
				// The blitter loads texels itself, but never a palette, so the TLUT still has to be
				// resident before it draws
				EnsureTlutResident(state);

				rdpq_blitparms_t parms = {};
				parms.tile = TILE0;
				// Source sub-rect in texel space, with a mirrored sprite expressed as a flip rather than
				// as reversed coordinates (the blitter takes extents, not a pair of corners)
				parms.s0 = winS0;
				parms.t0 = winT0;
				parms.width = winS1 - winS0;
				parms.height = winT1 - winT0;
				parms.flip_x = (s1 < s0);
				parms.flip_y = (t1 < t0);
				parms.scale_x = (parms.width > 0 ? (x1 - x0) / float(parms.width) : 1.0f);
				parms.scale_y = (parms.height > 0 ? (y1 - y0) / float(parms.height) : 1.0f);
				// Tells the blitter to overlap its chunks by a texel, which is what keeps a bilinear tap
				// at a chunk seam from sampling outside the chunk
				parms.filtering = (state.Filter == FILTER_BILINEAR);
				// The blitter loads its chunks row by row from the sub-rect's first texel on, which has to be an
				// aligned one (see AlignWindowStart). The texels that adds in front keep the scale and land outside
				// the rectangle - before it, or past its end when mirrored - where a scissor around the rectangle
				// keeps them off the screen. The scissor of the dispatch is known here (ApplyScissor() runs first).
				float blitX = x0;
				const std::int32_t loadS0 = AlignWindowStart(surface_get_format(state.Texture), winS0);
				const bool clipToRect = (loadS0 != winS0 && appliedScissor[0] >= 0);
				if (clipToRect) {
					const float clipX0 = std::max(x0, float(appliedScissor[0]));
					const float clipY0 = std::max(y0, float(appliedScissor[1]));
					const float clipX1 = std::min(x1, float(appliedScissor[0] + appliedScissor[2]));
					const float clipY1 = std::min(y1, float(appliedScissor[1] + appliedScissor[3]));
					if (clipX1 <= clipX0 || clipY1 <= clipY0) {
						return;
					}
					if (!parms.flip_x) {
						blitX -= float(winS0 - loadS0) * parms.scale_x;
					}
					parms.width += winS0 - loadS0;
					parms.s0 = loadS0;
					rdpq_set_scissor(clipX0, clipY0, clipX1, clipY1);
				}
				// The blitter loads its chunks over TMEM the previous primitive may still read; autosync
				// covers its own chunks, and these two cover what came before it
				rdpq_sync_load();
				rdpq_sync_tile();
				rdpq_tex_blit(state.Texture, blitX, y0, &parms);
				if (clipToRect) {
					rdpq_set_scissor(appliedScissor[0], appliedScissor[1], appliedScissor[0] + appliedScissor[2],
						appliedScissor[1] + appliedScissor[3]);
				}

				// The blitter left its own last chunk in the texel half of TMEM, and programmed TILE0 - and TILE1 as
				// well, the tile its loader loads whole-row chunks through (LOAD_BLOCK). Slot 1 kept its cached
				// descriptor before: the next upload there skipped its SET_TILE whenever it matched what the slot
				// held before the blit, and loaded and drew through the blitter's RGBA16 load tile of pitch 0.
				tmemWindow.Valid = false;
				tmemLoaderSurface = nullptr;
				tmemImageBuffer = nullptr;
				tmemSlots[0].Configured = false;
				tmemSlots[1].Configured = false;
				tmemCurrentSlot = 0;
				tmemNeedsSync = true;
				// A direct-color blit chunks through all 4 KB of TMEM and overwrote any resident TLUT in
				// the upper half - the same cross-invalidation UploadWindow does for its >2 KB windows.
				// (A CI blit's chunks stay in the lower half, its budget, so the TLUT survives those.)
				if (state.Tlut == nullptr) {
					tmemTlut = nullptr;
				}
				if (TraceDrawStatistics) {
					stats.Blits++;
					static bool tracedBlit = false;
					if (!tracedBlit) {
						tracedBlit = true;
						LOGI("Blit path: surface {}x{} stride {}, src ({},{})-({},{}), screen ({},{})-({},{}), scale {}/{}",
							state.Texture->width, state.Texture->height, state.Texture->stride,
							winS0, winT0, winS1, winT1, std::int32_t(x0), std::int32_t(y0),
							std::int32_t(x1), std::int32_t(y1), parms.scale_x, parms.scale_y);
					}
				}
				return;
			}

			ApplyDrawState(state);
			UploadWindow(state, winS0, winT0, winS1, winT1);
			const std::uint32_t rectStart = (TraceDrawStatistics ? std::uint32_t(get_ticks()) : 0);
			rdpq_texture_rectangle_scaled(CurrentTile(), x0, y0, x1, y1, s0, t0, s1, t1);
			if (TraceDrawStatistics) { stats.Rects++; traceRectTicks += std::uint32_t(get_ticks()) - rectStart; }
		}

		/** @brief Rounds to the nearest integer, halves away from zero - `std::lround` is an out-of-line libm call here */
		inline std::int32_t RoundToInt(float value)
		{
			return std::int32_t(value >= 0.0f ? value + 0.5f : value - 0.5f);
		}

		/**
			@brief Draws an upright sprite rectangle, the most common primitive of a frame

			The same rectangle SubmitTexturedRect() produces, computed in integers from the start: the corners are
			rounded onto the RDP's grid (10.2 screen, 10.5 texel coordinates) once, and the texel window, the
			steps and the command all come from those integers. The general function snaps each corner in float
			first - eight float divisions - then derives the window in float and has
			rdpq_texture_rectangle_scaled() convert everything again, which cost ~45 us a sprite on this CPU. A
			sprite whose window does not fit TMEM at once (drawn in bands or by the blitter) still goes through
			SubmitTexturedRect().

			A point-sampled mirrored sprite (the texel coordinates reversed) starts one 1/32-texel step inside
			its far edge, for the reason DispatchTileRecords() gives: from the edge itself its first column
			sampled the edge texel, clamped back onto the last one, which then showed twice while the first
			never did. A filtered one keeps the edge, as before: the RDP's bilinear taps take the texel at the
			sample position and the next one, so one step inside would still be nearly all edge texel.
		*/
		void SubmitSpriteRect(const DrawState& state, float x0, float y0, float x1, float y1,
			float s0, float t0, float s1, float t1)
		{
			const bool bilinear = (state.Filter == FILTER_BILINEAR);
			std::int32_t qx0 = RoundToInt(x0 * 4.0f), qy0 = RoundToInt(y0 * 4.0f);
			std::int32_t qx1 = RoundToInt(x1 * 4.0f), qy1 = RoundToInt(y1 * 4.0f);
			std::int32_t qs0 = RoundToInt(s0 * 32.0f), qt0 = RoundToInt(t0 * 32.0f);
			const std::int32_t qs1 = RoundToInt(s1 * 32.0f), qt1 = RoundToInt(t1 * 32.0f);
			if (qx1 <= qx0 || qy1 <= qy0) {
				return;
			}
			// Texel coordinates of a sprite are never negative, so the shifts are floor and ceil
			std::int32_t winS0 = std::min(qs0, qs1) >> 5, winS1 = (std::max(qs0, qs1) + 31) >> 5;
			std::int32_t winT0 = std::min(qt0, qt1) >> 5, winT1 = (std::max(qt0, qt1) + 31) >> 5;
			ClampWindow(state.Texture, winS0, winT0, winS1, winT1, bilinear);
			if (winS1 <= winS0 || winT1 <= winT0 || std::min(qs0, qs1) < 0 || std::min(qt0, qt1) < 0 ||
				!WindowFits(state.Texture, winS0, winT0, winS1, winT1)) {
				SubmitTexturedRect(state, x0, y0, x1, y1, s0, t0, s1, t1);
				return;
			}

			ApplyDrawState(state);
			UploadWindow(state, winS0, winT0, winS1, winT1);

			std::int32_t dsdx = ((qs1 - qs0) << 7) / (qx1 - qx0), dtdy = ((qt1 - qt0) << 7) / (qy1 - qy0);
			if (dsdx < 0 && !bilinear) { qs0--; }
			if (dtdy < 0 && !bilinear) { qt0--; }
			if (qx0 < 0) { qs0 -= (qx0 * dsdx) >> 7; qx0 = 0; if (qx0 >= qx1) { return; } }
			if (qy0 < 0) { qt0 -= (qy0 * dtdy) >> 7; qy0 = 0; if (qy0 >= qy1) { return; } }
			if (qx1 > 1024 * 4 - 1) { qx1 = 1024 * 4 - 1; if (qx0 >= qx1) { return; } }
			if (qy1 > 1024 * 4 - 1) { qy1 = 1024 * 4 - 1; if (qy0 >= qy1) { return; } }
			const std::uint32_t rectStart = (TraceDrawStatistics ? std::uint32_t(get_ticks()) : 0);
			__rdpq_texture_rectangle_raw_fx(CurrentTile(), std::uint16_t(qx0), std::uint16_t(qy0), std::uint16_t(qx1), std::uint16_t(qy1),
				std::uint16_t(qs0), std::uint16_t(qt0), std::int16_t(dsdx), std::int16_t(dtdy));
			if (TraceDrawStatistics) { stats.Rects++; traceRectTicks += std::uint32_t(get_ticks()) - rectStart; }
		}

		/** @brief Rounds down - `std::floor` is an out-of-line libm call here as well */
		inline std::int32_t FloorToInt(float value)
		{
			const std::int32_t result = std::int32_t(value);
			return (float(result) > value ? result - 1 : result);
		}

		/** @brief Words of the texture rectangle of a tile, without the tile descriptor it is drawn with */
		struct TileRect
		{
			std::uint32_t End, Start;		// Corners on the screen, 10.2
			std::uint32_t Texel;			// Texel the rectangle starts at, 10.5
			std::uint32_t Step;				// Texels per pixel, 5.10
		};

		/**
			@brief Works out the rectangle of a tile of a scaled layer, or of a tile that is not whole on the screen

			The corner (@p x0, @p y0) is that of a tile of a layer that is not scaled, in 10.2.

			A mirrored tile runs its texels backwards from its far edge, which is one step past the window's
			last texel: started exactly there, the first column would sample the edge itself (clamped back onto
			the last texel, which then showed twice while the first never did), so it starts one 1/32-texel step
			inside.

			Returns false if the tile is out of the scissor.
		*/
		DEATH_NEVER_INLINE bool ResolveTileRect(const TileRecord& tile, const Transform2D& raster, bool scaled,
			std::int32_t x0, std::int32_t y0, TileRect& rect)
		{
			constexpr std::int32_t Size = TileRecord::Size;
			std::int32_t x1 = x0 + Size * 4, y1 = y0 + Size * 4;
			bool flipX = ((tile.Flags & TileRecord::FlipX) != 0);
			bool flipY = ((tile.Flags & TileRecord::FlipY) != 0);
			if (scaled) {
				float px0 = raster.Xx * float(tile.Column * Size) + raster.Tx, py0 = raster.Yy * float(tile.Row * Size) + raster.Ty;
				float px1 = px0 + raster.Xx * float(Size), py1 = py0 + raster.Yy * float(Size);
				// A mirrored view turns the rectangle over, and its texels with it
				if (px0 > px1) { std::swap(px0, px1); flipX = !flipX; }
				if (py0 > py1) { std::swap(py0, py1); flipY = !flipY; }
				x0 = std::int32_t(px0 * 4.0f);
				y0 = std::int32_t(py0 * 4.0f);
				x1 = std::int32_t(px1 * 4.0f);
				y1 = std::int32_t(py1 * 4.0f);
			}
			if (x1 == x0 || y1 == y0 || x1 <= appliedScissor[0] * 4 || x0 >= (appliedScissor[0] + appliedScissor[2]) * 4 ||
				y1 <= appliedScissor[1] * 4 || y0 >= (appliedScissor[1] + appliedScissor[3]) * 4) {
				return false;
			}
			std::int32_t s0 = tile.TexX << 5, t0 = tile.TexY << 5;
			std::int32_t dsdx = ((Size << 5) << 7) / (x1 - x0), dtdy = ((Size << 5) << 7) / (y1 - y0);
			if (flipX) { s0 += (Size << 5) - 1; dsdx = -dsdx; }
			if (flipY) { t0 += (Size << 5) - 1; dtdy = -dtdy; }
			if (x0 < 0) { s0 -= (x0 * dsdx) >> 7; x0 = 0; }
			if (y0 < 0) { t0 -= (y0 * dtdy) >> 7; y0 = 0; }
			x1 = std::min<std::int32_t>(x1, 1024 * 4 - 1);
			y1 = std::min<std::int32_t>(y1, 1024 * 4 - 1);
			if (x0 >= x1 || y0 >= y1) {
				return false;
			}
			rect.End = (std::uint32_t(x1) << 12) | std::uint32_t(y1);
			rect.Start = (std::uint32_t(x0) << 12) | std::uint32_t(y0);
			rect.Texel = (std::uint32_t(std::uint16_t(s0)) << 16) | std::uint16_t(t0);
			rect.Step = (std::uint32_t(std::uint16_t(dsdx)) << 16) | std::uint16_t(dtdy);
			return true;
		}

		/** @brief Draws a tile whose texel format is too wide for TMEM to hold it whole, the general path bands it */
		DEATH_NEVER_INLINE void SubmitWideTile(const DrawState& state, const TileRecord& tile, const Transform2D& raster)
		{
			constexpr std::int32_t Size = TileRecord::Size;
			float px0 = raster.Xx * float(tile.Column * Size) + raster.Tx, py0 = raster.Yy * float(tile.Row * Size) + raster.Ty;
			float px1 = px0 + raster.Xx * float(Size), py1 = py0 + raster.Yy * float(Size);
			float s0 = float(tile.TexX), t0 = float(tile.TexY), s1 = float(tile.TexX + Size), t1 = float(tile.TexY + Size);
			if ((tile.Flags & TileRecord::FlipX) != 0) { std::swap(s0, s1); }
			if ((tile.Flags & TileRecord::FlipY) != 0) { std::swap(t0, t1); }
			if (px0 > px1) { std::swap(px0, px1); std::swap(s0, s1); }
			if (py0 > py1) { std::swap(py0, py1); std::swap(t0, t1); }
			SubmitTexturedRect(state, px0, py0, px1, py1, s0, t0, s1, t1);
		}

		/**
			@brief Draws a tile layer given as packed records (see TileRecord), one textured rectangle per tile

			The per-tile work is what is left of drawing a tile once everything about it is an integer: where it
			goes, whether its 32x32 texel window is resident (the tiles arrive grouped by the atlas slot they
			sample), and the rectangle itself in the encoding of the command (10.2 screen coordinates, 10.5 texel
			coordinates, 5.10 steps). The window is exactly the tile's texels - it has to cover everything the
			rectangle can sample, and a window one texel short made the RDP sample outside what was loaded and
			wedge with TMEM, pipe and DMA busy, a hard hang on hardware.

			Nearly every layer is drawn 1:1. Its tiles are then whole steps of 32 pixels from the first one, which
			is the only position that has to be transformed. The tiles of any other layer, and those that are not
			whole on the screen, are worked out one by one (see ResolveTileRect).

			The layer tint rides the PRIM colour, with the tile's own alpha folded into it - re-applied only
			when the alpha changes, which within a layer is nearly never.

			A layer's window reaches a tile or two past every edge of the screen, and a tile wholly outside the
			scissor is not submitted at all: the RDP would have discarded every pixel of it, but only after its
			window had been loaded - a quarter of a layer's tiles, and their loads, went that way.

			All windows of a mesh have the same size and texture. Once both slots of TMEM are set up for them,
			the only thing a window needs is its LOAD_TILE into the slot the previous one is not in, which is
			what UploadWindow() would come to after all its checks.
		*/
		void DispatchTileRecords(DrawState& state, const float* records, std::int32_t count, const Transform2D& raster,
			const float* layerColor)
		{
			constexpr std::int32_t Size = TileRecord::Size;
			constexpr std::int32_t Span = Size * 4;				// One tile in 10.2 screen coordinates
			constexpr std::uint32_t LastTexel = (Size << 5) - 1;	// The far edge of a tile, one step inside
			constexpr std::uint32_t Step = 1024, StepSign = 0xF800;	// One texel per pixel, and what makes it -1024

			const TileRecord* tiles = reinterpret_cast<const TileRecord*>(records);
			const surface_t* surface = state.Texture;
			const tex_format_t fmt = surface_get_format(surface);
			const std::uint8_t tintR = QuantizeChannel(layerColor[0]), tintG = QuantizeChannel(layerColor[1]),
				tintB = QuantizeChannel(layerColor[2]);
			std::int32_t lastAlpha = -1;
			// The fit of a window depends only on its size and on where its first texel falls within a TMEM word
			// (see WindowFits), and the tiles of an atlas without padding all start on a word
			const std::int32_t wordTexelMask = (64 / TEX_FORMAT_BITDEPTH(fmt)) - 1;
			const bool alignedTileFits = WindowFits(surface, 0, 0, Size, Size);
			const std::int32_t tilePitch = TmemPitch(fmt, Size);

			// Where the tiles start that are in the scissor (ApplyScissor() has run for this draw) and need no clipping,
			// none of them in a layer that is not drawn 1:1
			const bool scaled = (raster.Xx != 1.0f || raster.Yy != 1.0f);
			std::int32_t originX = 0, originY = 0, firstX = 0, firstY = 0;
			std::uint32_t rangeX = 0, rangeY = 0;
			if (!scaled) {
				// A whole pixel comes out of the projection with a rounding error, which must not move the layer
				constexpr float Tolerance = 1.0f / 16.0f;
				originX = FloorToInt(raster.Tx * 4.0f + Tolerance);
				originY = FloorToInt(raster.Ty * 4.0f + Tolerance);
				firstX = std::max<std::int32_t>(appliedScissor[0] * 4 - Span + 1, 0);
				firstY = std::max<std::int32_t>(appliedScissor[1] * 4 - Span + 1, 0);
				const std::int32_t endX = std::min<std::int32_t>((appliedScissor[0] + appliedScissor[2]) * 4, 1024 * 4 - Span);
				const std::int32_t endY = std::min<std::int32_t>((appliedScissor[1] + appliedScissor[3]) * 4, 1024 * 4 - Span);
				rangeX = std::uint32_t(std::max<std::int32_t>(endX - firstX, 0));
				rangeY = std::uint32_t(std::max<std::int32_t>(endY - firstY, 0));
			}

			std::uint32_t residentTexel = UINT32_MAX;
			std::uint32_t tileBits = 0;
			bool slotsReady = false;

			for (const TileRecord* end = tiles + count; tiles != end; tiles++) {
				const TileRecord& tile = *tiles;
				// Both coordinates at once, the horizontal one in the upper half
				const std::uint32_t texel = *reinterpret_cast<const AliasedWord*>(&tile.TexX);

				std::uint32_t rectEnd, rectStart, rectTexel, rectStep;
				const std::int32_t x = originX + tile.Column * Span, y = originY + tile.Row * Span;
				if (std::uint32_t(x - firstX) < rangeX && std::uint32_t(y - firstY) < rangeY) {
					rectStart = (std::uint32_t(x) << 12) | std::uint32_t(y);
					rectEnd = rectStart + ((std::uint32_t(Span) << 12) | std::uint32_t(Span));
					rectTexel = texel << 5;
					rectStep = (Step << 16) | Step;
					if (tile.Flags != 0) {
						if ((tile.Flags & TileRecord::FlipX) != 0) { rectTexel |= LastTexel << 16; rectStep ^= StepSign << 16; }
						if ((tile.Flags & TileRecord::FlipY) != 0) { rectTexel |= LastTexel; rectStep ^= StepSign; }
					}
				} else {
					TileRect rect;
					if (!ResolveTileRect(tile, raster, scaled, x, y, rect)) {
						continue;
					}
					rectEnd = rect.End;
					rectStart = rect.Start;
					rectTexel = rect.Texel;
					rectStep = rect.Step;
				}

				if (tile.Alpha != lastAlpha) {
					lastAlpha = tile.Alpha;
					state.PrimColor = PackRgba(tintR, tintG, tintB, QuantizeChannel(layerColor[3] * (float(tile.Alpha) * (1.0f / 255.0f))));
					ApplyDrawState(state);
				}

				if (texel != residentTexel) {
					const std::int32_t winS0 = tile.TexX, winT0 = tile.TexY;
					const std::int32_t winS1 = winS0 + Size, winT1 = winT0 + Size;
					if (winS1 > surface->width || winT1 > surface->height) {
						continue;
					}
					const bool aligned = ((winS0 & wordTexelMask) == 0);
					if (slotsReady && aligned) {
						LoadNextWindow(winS0, winT0, winS1, winT1);
					} else if (aligned ? alignedTileFits : WindowFits(surface, winS0, winT0, winS1, winT1)) {
						UploadWindow(state, winS0, winT0, winS1, winT1);
						slotsReady = AreSlotsReady(state, tilePitch, tilePitch * Size);
					} else {
						SubmitWideTile(state, tile, raster);
						residentTexel = UINT32_MAX;
						slotsReady = false;
						continue;
					}
					residentTexel = texel;
					tileBits = std::uint32_t(tmemCurrentSlot) << 24;
				}

				const std::uint32_t rectTicks = (TraceDrawStatistics ? std::uint32_t(get_ticks()) : 0);
				__rdpq_texture_rectangle(rectEnd, tileBits | rectStart, rectTexel, rectStep);
				if (TraceDrawStatistics) { stats.Rects++; traceRectTicks += std::uint32_t(get_ticks()) - rectTicks; }
			}
		}

		/** @brief One textured triangle; a window bigger than TMEM is clamped (nothing on this tier draws one) */
		void SubmitTexturedTriangle(const DrawState& state, const float* v0, const float* v1, const float* v2)
		{
			const float minS = std::min(std::min(v0[2], v1[2]), v2[2]), maxS = std::max(std::max(v0[2], v1[2]), v2[2]);
			const float minT = std::min(std::min(v0[3], v1[3]), v2[3]), maxT = std::max(std::max(v0[3], v1[3]), v2[3]);
			std::int32_t winS0 = std::int32_t(minS), winT0 = std::int32_t(minT);
			std::int32_t winS1 = std::int32_t(maxS), winT1 = std::int32_t(maxT);
			if (float(winS0) > minS) { winS0--; }
			if (float(winT0) > minT) { winT0--; }
			if (float(winS1) < maxS) { winS1++; }
			if (float(winT1) < maxT) { winT1++; }
			ClampWindow(state.Texture, winS0, winT0, winS1, winT1, state.Filter == FILTER_BILINEAR);
			if (!WindowFits(state.Texture, winS0, winT0, winS1, winT1)) {
				// TODO: split rotated primitives like the rectangle path splits axis-aligned ones if a
				// rotated sprite ever grows past TMEM; today the biggest rotated frames stay well below it
				const tex_format_t fmt = surface_get_format(state.Texture);
				const std::int32_t loadS0 = AlignWindowStart(fmt, winS0);
				while (TmemPitch(fmt, winS1 - loadS0) > TmemBudget(fmt) && winS1 - winS0 > 8) {
					winS1--;
				}
				const std::int32_t maxRows = TmemBudget(fmt) / TmemPitch(fmt, winS1 - loadS0);
				if (winT1 - winT0 > maxRows) {
					winT1 = winT0 + maxRows;
				}
				if (!warnedOversizedTriangle) {
					warnedOversizedTriangle = true;
					LOGW("A rotated primitive samples a window bigger than TMEM; its texture is clamped");
				}
			}
			ApplyDrawState(state);
			UploadWindow(state, winS0, winT0, winS1, winT1);
			rdpq_triangle(&triFmtTex[tmemCurrentSlot], v0, v1, v2);
			if (TraceDrawStatistics) { stats.Triangles++; }
		}

		/**
			@brief Submits one quad (textured or untextured)

			Corners 0/1 share the sprite's local x = 1 edge and 2/3 its x = 0 edge, 0/2 the y = 0 edge and
			1/3 the y = 1 edge (see the corner synthesis in Dispatch), so an axis-aligned quad is exactly
			the case where those pairs agree on the other axis - and it goes out as a TEXTURE_RECTANGLE,
			the RDP's cheapest primitive. Anything rotated goes out as a triangle pair.
		*/
		/**
			@brief A rotated rectangle whose texels do not fit TMEM, through the blitter

			The triangle path holds ONE window per primitive and clamps a bigger one (see
			SubmitTexturedTriangle), which is fine for the rotated sprites of the game - none of them
			outgrows TMEM - but not for the legacy menu's 128x128 logo tile (16 KB of CI8), rotated with
			its layer. @ref rdpq_tex_blit chunks a surface of any size and takes a rotation about a
			hotspot, so a quad that is still a rectangle (its two edges perpendicular: a rotation and a
			scale of the sprite, no shear) goes there instead. Returns false for anything else, which
			keeps the triangle path.

			Corner order is the sprite's (see the instance loop): 2 is the origin, 0 lies along the
			U edge, 3 along the V edge. The blitter's theta rotates the U axis counter-clockwise on
			screen, i.e. `(cos, -sin)` in a y-down raster (see its transform matrix).
		*/
		bool SubmitRotatedRectBlit(const DrawState& state, const float* px, const float* py, const float* pu, const float* pv,
			float dx, float dy)
		{
			const float minS = std::min(std::min(pu[0], pu[1]), std::min(pu[2], pu[3])), maxS = std::max(std::max(pu[0], pu[1]), std::max(pu[2], pu[3]));
			const float minT = std::min(std::min(pv[0], pv[1]), std::min(pv[2], pv[3])), maxT = std::max(std::max(pv[0], pv[1]), std::max(pv[2], pv[3]));
			std::int32_t winS0 = std::int32_t(minS), winT0 = std::int32_t(minT);
			std::int32_t winS1 = std::int32_t(maxS), winT1 = std::int32_t(maxT);
			if (float(winS0) > minS) { winS0--; }
			if (float(winT0) > minT) { winT0--; }
			if (float(winS1) < maxS) { winS1++; }
			if (float(winT1) < maxT) { winT1++; }
			ClampWindow(state.Texture, winS0, winT0, winS1, winT1, state.Filter == FILTER_BILINEAR);
			if (WindowFits(state.Texture, winS0, winT0, winS1, winT1)) {
				return false;
			}
			const float ex = px[0] - px[2], ey = py[0] - py[2];	// along U
			const float fx = px[3] - px[2], fy = py[3] - py[2];	// along V
			const float eLen = sqrtf(ex * ex + ey * ey), fLen = sqrtf(fx * fx + fy * fy);
			if (eLen < 0.5f || fLen < 0.5f || std::abs(ex * fx + ey * fy) > 0.01f * eLen * fLen) {
				return false;
			}
			const float texelsS = std::abs(pu[0] - pu[2]), texelsT = std::abs(pv[3] - pv[2]);
			if (texelsS < 0.5f || texelsT < 0.5f) {
				return false;
			}
			// The blitter loads its chunks from the sub-rect's first texel on, which has to be an aligned one (see
			// AlignWindowStart). The axis-aligned blit cuts away the texels an earlier start adds with a scissor,
			// which cannot follow a rotated quad, so such a window keeps the triangle path instead. The window this
			// path exists for, the legacy menu's 128x128 tile, starts at column 0.
			if (AlignWindowStart(surface_get_format(state.Texture), winS0) != winS0) {
				return false;
			}

			ApplyDrawState(state);
			EnsureTlutResident(state);

			rdpq_blitparms_t parms = {};
			parms.tile = TILE0;
			parms.s0 = winS0;
			parms.t0 = winT0;
			parms.width = winS1 - winS0;
			parms.height = winT1 - winT0;
			parms.flip_x = (pu[0] < pu[2]);
			parms.flip_y = (pv[3] < pv[2]);
			parms.cx = parms.width / 2;
			parms.cy = parms.height / 2;
			parms.scale_x = eLen / texelsS;
			parms.scale_y = fLen / texelsT;
			parms.theta = atan2Approx(-ey, ex);
			parms.filtering = (state.Filter == FILTER_BILINEAR);
			// The screen point the source's centre lands on: the quad's centre (the window may be a
			// texel wider than the quad's texel span, the fraction of a texel that costs is invisible)
			const float centerX = (px[0] + px[1] + px[2] + px[3]) * 0.25f + dx;
			const float centerY = (py[0] + py[1] + py[2] + py[3]) * 0.25f + dy;

			rdpq_sync_load();
			rdpq_sync_tile();
			rdpq_tex_blit(state.Texture, centerX, centerY, &parms);

			// Same aftermath as the axis-aligned blit above
			tmemWindow.Valid = false;
			tmemLoaderSurface = nullptr;
			tmemImageBuffer = nullptr;
			tmemSlots[0].Configured = false;
			tmemSlots[1].Configured = false;
			tmemCurrentSlot = 0;
			tmemNeedsSync = true;
			if (state.Tlut == nullptr) {
				tmemTlut = nullptr;
			}
			if (TraceDrawStatistics) { stats.Blits++; }
			return true;
		}

		void SubmitQuadPrimitive(const DrawState& state, const float* px, const float* py, const float* pu, const float* pv,
			float dx = 0.0f, float dy = 0.0f)
		{
			if (state.Texture == nullptr) {
				ApplyDrawState(state);
				const float v0[2] = { px[0] + dx, py[0] + dy };
				const float v1[2] = { px[1] + dx, py[1] + dy };
				const float v2[2] = { px[2] + dx, py[2] + dy };
				const float v3[2] = { px[3] + dx, py[3] + dy };
				rdpq_triangle(&TRIFMT_FILL, v0, v1, v2);
				rdpq_triangle(&TRIFMT_FILL, v2, v1, v3);
				return;
			}

			const bool axisAligned = (px[0] == px[1] && px[2] == px[3] && py[0] == py[2] && py[1] == py[3]);
			if (axisAligned) {
				// The rectangle takes two opposite corners in increasing order; a mirrored sprite (a
				// negative scale in the model matrix) trades them over, and its texture coordinates travel
				// with them, which is what keeps the flip (the RDP steps S/T with negative increments)
				float x0 = px[2] + dx, u0 = pu[2], x1 = px[0] + dx, u1 = pu[0];
				if (x0 > x1) {
					std::swap(x0, x1);
					std::swap(u0, u1);
				}
				float y0 = py[0] + dy, v0 = pv[0], y1 = py[1] + dy, v1 = pv[1];
				if (y0 > y1) {
					std::swap(y0, y1);
					std::swap(v0, v1);
				}
				SubmitTexturedRect(state, x0, y0, x1, y1, u0, v0, u1, v1);
			} else {
				if (SubmitRotatedRectBlit(state, px, py, pu, pv, dx, dy)) {
					return;
				}
				const float v0[5] = { px[0] + dx, py[0] + dy, pu[0], pv[0], 1.0f };
				const float v1[5] = { px[1] + dx, py[1] + dy, pu[1], pv[1], 1.0f };
				const float v2[5] = { px[2] + dx, py[2] + dy, pu[2], pv[2], 1.0f };
				const float v3[5] = { px[3] + dx, py[3] + dy, pu[3], pv[3], 1.0f };
				SubmitTexturedTriangle(state, v0, v1, v2);
				SubmitTexturedTriangle(state, v2, v1, v3);
			}
		}

		/**
			@brief A turned quad of @ref DispatchQuadRecords(), corners in the order of SubmitQuadPrimitive()

			Both its triangles sample the same texels, so the state and the window are set up once for them. Returns
			false for a quad whose texels don't fit TMEM, which has to take the general path.
		*/
		bool SubmitTurnedQuad(const DrawState& state, const float* px, const float* py, const QuadRecord& quad,
			float s0, float t0, float s1, float t1)
		{
			std::int32_t winS0 = quad.TexX, winT0 = quad.TexY;
			std::int32_t winS1 = winS0 + (quad.TexW + QuadRecord::TexelScale - 1) / QuadRecord::TexelScale;
			std::int32_t winT1 = winT0 + (quad.TexH + QuadRecord::TexelScale - 1) / QuadRecord::TexelScale;
			ClampWindow(state.Texture, winS0, winT0, winS1, winT1, state.Filter == FILTER_BILINEAR);
			if (!WindowFits(state.Texture, winS0, winT0, winS1, winT1)) {
				return false;
			}
			ApplyDrawState(state);
			UploadWindow(state, winS0, winT0, winS1, winT1);
			const float v0[5] = { px[0], py[0], s1, t0, 1.0f };
			const float v1[5] = { px[1], py[1], s1, t1, 1.0f };
			const float v2[5] = { px[2], py[2], s0, t0, 1.0f };
			const float v3[5] = { px[3], py[3], s0, t1, 1.0f };
			const rdpq_trifmt_t* fmt = &triFmtTex[tmemCurrentSlot];
			rdpq_triangle(fmt, v0, v1, v2);
			rdpq_triangle(fmt, v2, v1, v3);
			if (TraceDrawStatistics) { stats.Triangles += 2; }
			return true;
		}

		/**
			@brief Draws a mesh given as packed quad records (see QuadRecord), the particles of a level

			An upright quad is one textured rectangle (SubmitSpriteRect()), a turned one a triangle pair. The colour
			goes through the PRIM register, changed only when it differs from the previous quad's. A quad outside
			the scissor is skipped, the records are every particle of the level (see TileMap::AppendDebrisRecord()).
		*/
		void DispatchQuadRecords(DrawState& state, const float* records, std::int32_t unitCount, const Transform2D& raster,
			const float* layerColor)
		{
			constexpr float EdgeStep = 1.0f / float(QuadRecord::EdgeScale);
			constexpr float TexelStep = 1.0f / float(QuadRecord::TexelScale);
			const float clipX0 = float(appliedScissor[0]), clipY0 = float(appliedScissor[1]);
			const float clipX1 = float(appliedScissor[0] + appliedScissor[2]), clipY1 = float(appliedScissor[1] + appliedScissor[3]);
			std::uint32_t lastColor = 0;
			bool hasColor = false;

			constexpr std::int32_t UnitsPerQuad = std::int32_t(sizeof(QuadRecord) / sizeof(TileRecord));
			for (std::int32_t i = 0; i + UnitsPerQuad <= unitCount; i += UnitsPerQuad) {
				QuadRecord quad;
				std::memcpy(&quad, records + std::size_t(i) * (sizeof(TileRecord) / sizeof(float)), sizeof(quad));

				const float ex = float(quad.Ex) * EdgeStep, ey = float(quad.Ey) * EdgeStep, fLen = float(quad.FLen) * EdgeStep;
				float s0 = float(quad.TexX), t0 = float(quad.TexY);
				float s1 = s0 + float(quad.TexW) * TexelStep, t1 = t0 + float(quad.TexH) * TexelStep;
				float x0 = raster.Xx * quad.X + raster.Tx, y0 = raster.Yy * quad.Y + raster.Ty;

				const bool upright = (quad.Ey == 0 && quad.Ex > 0);
				float px[4], py[4];
				if (upright) {
					float x1 = x0 + raster.Xx * ex, y1 = y0 + raster.Yy * fLen;
					// A mirrored view turns the rectangle over, and its texels with it
					if (x0 > x1) { std::swap(x0, x1); std::swap(s0, s1); }
					if (y0 > y1) { std::swap(y0, y1); std::swap(t0, t1); }
					if (x1 <= clipX0 || x0 >= clipX1 || y1 <= clipY0 || y0 >= clipY1) {
						continue;
					}
					px[0] = x0; py[0] = y0; px[1] = x1; py[1] = y1;
				} else {
					// The other edge is the first one turned a quarter and scaled to its own length
					const float eLen = sqrtf(ex * ex + ey * ey);
					if (eLen < 0.01f) {
						continue;
					}
					const float k = fLen / eLen;
					const float fx = -ey * k, fy = ex * k;
					const float dex = raster.Xx * ex, dey = raster.Yy * ey, dfx = raster.Xx * fx, dfy = raster.Yy * fy;
					// Corners 1, 2, 0 and 3 of the quad are the sprite corner order SubmitQuadPrimitive takes
					px[0] = x0 + dex; py[0] = y0 + dey;
					px[1] = x0 + dex + dfx; py[1] = y0 + dey + dfy;
					px[2] = x0; py[2] = y0;
					px[3] = x0 + dfx; py[3] = y0 + dfy;
					const float minX = std::min(std::min(px[0], px[1]), std::min(px[2], px[3]));
					const float maxX = std::max(std::max(px[0], px[1]), std::max(px[2], px[3]));
					const float minY = std::min(std::min(py[0], py[1]), std::min(py[2], py[3]));
					const float maxY = std::max(std::max(py[0], py[1]), std::max(py[2], py[3]));
					if (maxX <= clipX0 || minX >= clipX1 || maxY <= clipY0 || minY >= clipY1) {
						continue;
					}
				}

				const std::uint32_t color = PackRgba(quad.TintR, quad.TintG, quad.TintB, quad.Alpha);
				if (!hasColor || color != lastColor) {
					hasColor = true;
					lastColor = color;
					constexpr float ByteStep = 1.0f / 255.0f;
					state.PrimColor = PackRgba(QuantizeChannel(layerColor[0] * (float(quad.TintR) * ByteStep)),
						QuantizeChannel(layerColor[1] * (float(quad.TintG) * ByteStep)),
						QuantizeChannel(layerColor[2] * (float(quad.TintB) * ByteStep)),
						QuantizeChannel(layerColor[3] * (float(quad.Alpha) * ByteStep)));
				}

				if (upright) {
					SubmitSpriteRect(state, px[0], py[0], px[1], py[1], s0, t0, s1, t1);
				} else if (quad.Ey == 0 || state.Texture == nullptr || !SubmitTurnedQuad(state, px, py, quad, s0, t0, s1, t1)) {
					// Turned by a half, without a texture, or with too many texels
					const float pu[4] = { s1, s1, s0, s0 };
					const float pvv[4] = { t0, t1, t0, t1 };
					SubmitQuadPrimitive(state, px, py, pu, pvv);
				}
			}
		}

		/**
			@brief The run of identical texels last found in a one-row texture (see SubmitLineQuad)

			Keyed like the TMEM window, by the store and its content stamp, which is unique to the content - a texture
			freed and another loaded into the same memory has a different stamp. The run is in texels of the row.
		*/
		struct UniformTexelRun
		{
			const void* Buffer = nullptr;
			std::uint32_t Version = 0;
			std::int32_t S0 = 0, S1 = 0;
		};
		RDP_DISPATCH_STATE UniformTexelRun uniformTexelRun;

		/**
			@brief Whether every texel of `[s0, s1)` in a one-row 8 or 16 bpp surface is the same, and if so the whole run of them

			The texels are read back from the store the RDP samples (cached memory, written back after every upload),
			once for each run: a window inside the run last found answers without reading anything.
		*/
		bool FindUniformTexelRun(const DrawState& state, std::int32_t s0, std::int32_t s1, std::int32_t& runS0, std::int32_t& runS1)
		{
			const surface_t* surface = state.Texture;
			if (uniformTexelRun.Buffer == surface->buffer && uniformTexelRun.Version == state.TextureVersion &&
				s0 >= uniformTexelRun.S0 && s1 <= uniformTexelRun.S1) {
				runS0 = uniformTexelRun.S0;
				runS1 = uniformTexelRun.S1;
				return true;
			}
			const std::int32_t width = surface->width;
			const auto texelAt = [surface](std::int32_t s) -> std::uint32_t {
				return (TEX_FORMAT_BITDEPTH(surface_get_format(surface)) == 16
					? std::uint32_t(static_cast<const std::uint16_t*>(surface->buffer)[s])
					: std::uint32_t(static_cast<const std::uint8_t*>(surface->buffer)[s]));
			};
			const std::uint32_t value = texelAt(s0);
			for (std::int32_t s = s0 + 1; s < s1; s++) {
				if (texelAt(s) != value) {
					return false;
				}
			}
			runS0 = s0;
			runS1 = s1;
			while (runS0 > 0 && texelAt(runS0 - 1) == value) {
				runS0--;
			}
			while (runS1 < width && texelAt(runS1) == value) {
				runS1++;
			}
			uniformTexelRun.Buffer = surface->buffer;
			uniformTexelRun.Version = state.TextureVersion;
			uniformTexelRun.S0 = runS0;
			uniformTexelRun.S1 = runS1;
			return true;
		}

		/**
			@brief One segment of a textured line strip: the triangle pair SubmitQuadPrimitive() would draw, without its general cases

			The weapon wheel is the only line strip on this tier, and it sent ~80 segments a frame through the general
			quad path, which asked of every one of them whether it was a rectangle, whether its window outgrew TMEM
			enough to need the rotated blitter (the window computed and clamped for that), and then, per triangle,
			computed and clamped the same window again and re-applied the unchanged draw state - for two triangles
			that sample exactly the same span, because both carry the U of both ends of the segment. This computes the
			window once and submits the two triangles directly, with the same vertices in the same order, so the
			commands are the ones the general path produced. The draw state is applied once per strip by the caller.
			A segment that is a rectangle (exactly horizontal) or whose window does not fit still takes the general path.

			The other half of the cost was the TMEM loads, one per segment, as every segment samples its own span of
			the line texture. The wheel's texture is opaque white along all of its middle and fades out only at the
			ends, so most of its segments sample texels that are all the same - and then the window does not change
			what they draw. A texel outside the window is never read: the RDP clamps every sample to the loaded span,
			which only ever lands on another texel of the same value as long as the whole span holds that value. So a
			window inside such a run loads the whole run instead, through which every later segment inside the run is
			drawn with nothing reloaded, pixel for pixel as before. The spans are compared as loaded, i.e. from the
			word-aligned first texel the upload starts at (see AlignWindowStart), and the run is loaded from its first
			aligned texel on, so that no texel of a different value enters either window.
		*/
		void SubmitLineQuad(const DrawState& state, const float* px, const float* py, const float* pu, const float* pv)
		{
			const bool axisAligned = (px[0] == px[1] && px[2] == px[3] && py[0] == py[2] && py[1] == py[3]);
			// Both triangles hold corners of both ends, so they span the same texels: those of the segment's two ends
			const float minS = std::min(pu[0], pu[2]), maxS = std::max(pu[0], pu[2]);
			const float minT = std::min(pv[0], pv[2]), maxT = std::max(pv[0], pv[2]);
			std::int32_t winS0 = std::int32_t(minS), winT0 = std::int32_t(minT);
			std::int32_t winS1 = std::int32_t(maxS), winT1 = std::int32_t(maxT);
			if (float(winS0) > minS) { winS0--; }
			if (float(winT0) > minT) { winT0--; }
			if (float(winS1) < maxS) { winS1++; }
			if (float(winT1) < maxT) { winT1++; }
			ClampWindow(state.Texture, winS0, winT0, winS1, winT1, state.Filter == FILTER_BILINEAR);
			if (axisAligned || !WindowFits(state.Texture, winS0, winT0, winS1, winT1)) {
				SubmitQuadPrimitive(state, px, py, pu, pv);
				return;
			}

			const surface_t* surface = state.Texture;
			const tex_format_t fmt = surface_get_format(surface);
			const std::int32_t bpp = TEX_FORMAT_BITDEPTH(fmt);
			std::int32_t runS0, runS1;
			if (surface->height == 1 && (bpp == 8 || bpp == 16) && state.RepeatMaskS == 0 && state.RepeatMaskT == 0 &&
				FindUniformTexelRun(state, AlignWindowStart(fmt, winS0), winS1, runS0, runS1)) {
				// The run from its first word-aligned texel on - the segment's own span starts on a word as well, so it
				// stays inside
				const std::int32_t texelsPerWord = 64 / bpp;
				const std::int32_t loadS0 = (runS0 + texelsPerWord - 1) & ~(texelsPerWord - 1);
				if (WindowFits(surface, loadS0, winT0, runS1, winT1)) {
					winS0 = loadS0;
					winS1 = runS1;
				}
			}
			UploadWindow(state, winS0, winT0, winS1, winT1);

			const float v0[5] = { px[0], py[0], pu[0], pv[0], 1.0f };
			const float v1[5] = { px[1], py[1], pu[1], pv[1], 1.0f };
			const float v2[5] = { px[2], py[2], pu[2], pv[2], 1.0f };
			const float v3[5] = { px[3], py[3], pu[3], pv[3], 1.0f };
			rdpq_triangle(&triFmtTex[tmemCurrentSlot], v0, v1, v2);
			rdpq_triangle(&triFmtTex[tmemCurrentSlot], v2, v1, v3);
			if (TraceDrawStatistics) { stats.Triangles += 2; }
		}

		/**
			@brief Draws a textured strip that is a screen rectangle sampled row by row as texture rectangles, one per row

			The textured-background warp's bands are exactly that: a rectangle on screen whose texture coordinates
			form a trapezoid, the vertical coordinate constant along each row and the horizontal span changing from
			row to row. As a triangle pair each band needs its whole span of rows resident at once, and the busy
			bands next to the horizon span up to ~27 rows of a 256-wide RGBA16 source against the 8 that TMEM holds
			- measured, only ~5 of a frame's 34 bands fitted; the rest were clamped (the rows past the budget
			stretched the last loaded one into the stripes visible above and below the horizon) and ~11 of them even
			loaded more than TMEM holds, because the fit was judged on the strip's own span while a wrapping window
			loads whole rows. Cutting the bands up so each fits would take ~80 of them a frame against 34.

			A row of the band is one texture rectangle with its own start and step, which is the exact mapping
			(a triangle pair only approximates it, bending along the diagonal), and it samples one texel row -
			two with bilinear taps - so a TMEM window serves every consecutive row whose texels it holds, and a new
			one is loaded only where the rows run past it. A rectangle is also both the cheapest primitive for this
			CPU to set up and a small command for the RSP (16 bytes against ~176 for a shaded textured triangle).
			The per-vertex tint rides PRIM, set per row with the TintMix combiner instead of SHADE, and a band whose
			tint is complete is the tint colour alone: one flat rectangle, no texels at all.

			With @p pq, a q per vertex constant along each row, the texture coordinates are in perspective (see
			FixedFunctionPass.h): each row then takes its start, its step and its texel row exactly, worked out from the
			edges for that row, and wrapped into one period of the texture, so a band can span any number of them.

			Returns false for any other strip, which keeps the triangle path.
		*/
		bool SubmitRowBandStrip(const DrawState& state, const float* px, const float* py, const float* pu, const float* pv,
			const float* colors, float dx, float dy, const float* pq = nullptr)
		{
			// Two vertical edges (0-1 and 2-3), two horizontal ones (0-2 and 1-3), the vertical texel coordinate and
			// the colour constant along each row, and a wrapping texture, whose windows are whole rows
			if (state.Texture == nullptr || state.RepeatMaskS == 0 || state.RepeatMaskT != 0 ||
				px[0] != px[1] || px[2] != px[3] || py[0] != py[2] || py[1] != py[3] || pv[0] != pv[2] || pv[1] != pv[3]) {
				return false;
			}
			const bool perspective = (pq != nullptr);
			if (perspective && (pq[0] != pq[2] || pq[1] != pq[3] || pq[0] <= 0.0f || pq[1] <= 0.0f)) {
				return false;
			}
			if (colors != nullptr) {
				if (state.Combiner != CombShadeTintMix || !SameBits<4>(colors, colors + 8) || !SameBits<4>(colors + 4, colors + 12)) {
					return false;
				}
			}
			const tex_format_t fmt = surface_get_format(state.Texture);
			const std::int32_t bpp = TEX_FORMAT_BITDEPTH(fmt);
			const bool bilinear = (state.Filter == FILTER_BILINEAR);
			const std::int32_t surfW = state.Texture->width, surfH = state.Texture->height;
			const std::int32_t maxRows = TmemBudget(fmt) / TmemPitch(fmt, surfW);
			const std::int32_t rowTexels = (bilinear ? 2 : 1);
			if ((bpp != 8 && bpp != 16) || maxRows < rowTexels) {
				return false;
			}

			const float yA = py[0] + dy, yB = py[1] + dy;
			float xL = px[0] + dx, xR = px[2] + dx;
			std::int32_t left = 0, right = 2;	// The vertex pair on each vertical edge (the top one of each)
			if (xL > xR) {
				std::swap(xL, xR);
				std::swap(left, right);
			}
			if (xR <= xL || yB == yA) {
				return true;	// Covers no pixel, as its triangles would not either. A sliver still gets the row whose
								// centre it holds below - the rest of the band leaves that row to it.
			}
			// Everything along the band is linear in the row, so the loop steps it from the first row's centre in
			// fixed point, 16 fraction bits below the command's own encodings (10.5 texel coordinates, 5.10 steps,
			// 8-bit colour channels) - float-to-int conversions are what a row would otherwise cost on this CPU.
			// Everything has to stay inside those encodings, which a strip of the warp always does.
			const float invWidth = 1.0f / (xR - xL);
			const float dsdxA = (pu[right] - pu[left]) * invWidth, dsdxB = (pu[right + 1] - pu[left + 1]) * invWidth;
			// In perspective each row is wrapped into a period anyway
			for (std::int32_t i = 0; i < 4 && !perspective; i++) {
				if (std::abs(pu[i]) > 1000.0f || std::abs(pv[i]) > 1000.0f) {
					return false;
				}
			}
			if (std::abs(dsdxA) > 15.0f || std::abs(dsdxB) > 15.0f) {
				return false;
			}

			if (TraceDrawStatistics) { stats.Strips++; }
			// A row belongs to the band that holds its centre, so neighbouring bands neither overlap nor leave a gap
			const auto ceilToInt = [](float v) { std::int32_t i = std::int32_t(v); return (float(i) < v ? i + 1 : i); };
			const std::int32_t rowFirst = std::max<std::int32_t>(ceilToInt(std::min(yA, yB) - 0.5f), 0);
			const std::int32_t rowEnd = std::min<std::int32_t>(ceilToInt(std::max(yA, yB) - 0.5f), 1023);
			const std::int32_t qxLeft = RoundToInt(xL * 4.0f);
			const std::int32_t qx0 = std::max<std::int32_t>(qxLeft, 0), qx1 = std::min<std::int32_t>(RoundToInt(xR * 4.0f), 1024 * 4 - 1);
			if (rowFirst >= rowEnd || qx0 >= qx1) {
				return true;
			}

			const float invHeight = 1.0f / (yB - yA);
			const float f0 = (float(rowFirst) + 0.5f - yA) * invHeight;
			const auto toFixed = [](float v) { return std::int32_t(v >= 0.0f ? v * 65536.0f + 0.5f : v * 65536.0f - 0.5f); };
			const auto firstAndStep = [&](float a, float b, float scale, std::int32_t& value, std::int32_t& step) {
				value = toFixed((a + f0 * (b - a)) * scale);
				step = toFixed((b - a) * invHeight * scale);
			};
			// Where a row moves on by two texel rows or more - the bands next to the horizon, squeezed that much and
			// mostly under its tint - the band samples every other row of the source, loaded through a view of it
			// with twice the stride and half the height. A window then reaches twice as far down, which takes the
			// frame's loads back to what the old clamped bands cost, and a tap blends two rows that the pixel spans
			// anyway instead of two neighbours of which the next row skips past both.
			surface_t everyOtherRow;
			const surface_t* source = state.Texture;
			std::int32_t rowStep = 1;
			// In perspective, where the band moves on slowest
			const float rowRate = std::abs((pv[1] - pv[0]) * invHeight) * (perspective ? std::min(pq[1] / pq[0], pq[0] / pq[1]) : 1.0f);
			if (rowRate >= 2.0f && (surfH & 1) == 0) {
				everyOtherRow = *state.Texture;
				everyOtherRow.stride *= 2;
				everyOtherRow.height /= 2;
				source = &everyOtherRow;
				rowStep = 2;
			}
			const std::int32_t sourceH = surfH / rowStep;
			std::int32_t tFix, tStep, sFix, sStep, dsdxFix, dsdxStep;
			firstAndStep(pv[0], pv[1], 32.0f / float(rowStep), tFix, tStep);
			firstAndStep(pu[left], pu[left + 1], 32.0f, sFix, sStep);
			firstAndStep(dsdxA, dsdxB, 1024.0f, dsdxFix, dsdxStep);
			const auto fromFixed = [](std::int32_t v) { return (v + 0x8000) >> 16; };
			// In perspective, the texel row, the start and the step of a row as the fixed-point values above, each of them
			// u * q, v * q and q linear down the band and divided per row, the start and the texel row wrapped into a period
			const float qA = (perspective ? pq[0] : 1.0f), qB = (perspective ? pq[1] : 1.0f);
			const auto perspectiveAt = [&](std::int32_t row, std::int32_t& t, std::int32_t& s, std::int32_t& dsdx) {
				const float f = (float(row) + 0.5f - yA) * invHeight;
				const float invQ = 1.0f / (qA + (qB - qA) * f);
				const auto at = [&](float a, float b) { return (a * qA + (b * qB - a * qA) * f) * invQ; };
				float tv = at(pv[0], pv[1]);
				tv -= std::floor(tv / float(surfH)) * float(surfH);
				float sv = at(pu[left], pu[left + 1]);
				sv -= std::floor(sv / float(surfW)) * float(surfW);
				t = toFixed(tv * 32.0f / float(rowStep));
				s = toFixed(sv * 32.0f);
				dsdx = toFixed((at(pu[right], pu[right + 1]) - at(pu[left], pu[left + 1])) * invWidth * 1024.0f);
			};
			const auto perspectiveT = [&](std::int32_t row) {
				std::int32_t t, s, dsdx;
				perspectiveAt(row, t, s, dsdx);
				return t;
			};
			if (perspective) {
				// Which way the windows go along the band, before the wrapping
				tStep = (pv[1] > pv[0] ? 1 : -1);
			}

			DrawState rowState = state;
			rowState.Texture = source;
			std::int32_t colorFix[4], colorStep[4];
			// The row's colour. The tint weight is kept at its full 8 bits although the target has only 5 per channel:
			// rounded to the target's depth, every pixel of a row crossed a 5-bit step on the same row, and the tint
			// came out as a staircase of two-row bands - with the full weight the steps fall on different rows per pixel
			const auto tintColor = [&]() {
				std::uint32_t packed = 0;
				for (std::int32_t i = 0; i < 4; i++) {
					packed = (packed << 8) | std::uint32_t(std::clamp<std::int32_t>(fromFixed(colorFix[i]), 0, 255));
				}
				return packed;
			};
			if (colors != nullptr) {
				// A tint that covers the whole band leaves nothing of the texture: the band is its colour
				if (QuantizeChannel(colors[3]) == 255 && QuantizeChannel(colors[7]) == 255 &&
					SameBits<3>(colors, colors + 4)) {
					rowState.Texture = nullptr;
					rowState.Tlut = nullptr;
					rowState.Combiner = CombFlat;
					rowState.PrimColor = PackRgba(QuantizeChannel(colors[0]), QuantizeChannel(colors[1]), QuantizeChannel(colors[2]), 255);
					ApplyDrawState(rowState);
					__rdpq_fill_rectangle_fx(qx0, rowFirst * 4, qx1, rowEnd * 4);
					if (TraceDrawStatistics) { stats.Rects++; }
					return true;
				}
				// The warp's tint has the same colour at both ends of a band and only its weight changes from row to row
				const bool sameColor = SameBits<3>(colors, colors + 4);
				for (std::int32_t i = 0; i < 3; i++) {
					if (sameColor) {
						colorFix[i] = toFixed(std::clamp(colors[i], 0.0f, 1.0f) * 255.0f);
						colorStep[i] = 0;
					} else {
						firstAndStep(std::clamp(colors[i], 0.0f, 1.0f), std::clamp(colors[4 + i], 0.0f, 1.0f), 255.0f, colorFix[i], colorStep[i]);
					}
				}
				firstAndStep(std::clamp(colors[3], 0.0f, 1.0f), std::clamp(colors[7], 0.0f, 1.0f), 255.0f, colorFix[3], colorStep[3]);
				rowState.Combiner = CombTintMix;
				rowState.PrimColor = tintColor();
			}
			ApplyDrawState(rowState);
			// The colour channels are packed once then and only the weight is stepped and packed per row
			const bool tintAlphaOnly = (colors != nullptr && colorStep[0] == 0 && colorStep[1] == 0 && colorStep[2] == 0);
			const std::uint32_t tintRgb = rowState.PrimColor & 0xFFFFFF00u;

			// The texel rows a row samples: its own, and the one below for the bilinear taps. Clamped into the
			// surface; a tap past the last row is clamped by the tile descriptor, as in every other path.
			const std::int32_t maxQt = sourceH * 32 - 1;
			const auto rowTexelsAt = [&](std::int32_t tValue, std::int32_t& n0, std::int32_t& n1) {
				const std::int32_t qt = std::clamp<std::int32_t>(fromFixed(tValue), 0, maxQt);
				n0 = qt >> 5;
				n1 = std::min<std::int32_t>(n0 + rowTexels, sourceH);
				return qt;
			};
			// The bands arrive one after another and each continues the texel rows of the one before, so the window
			// the previous band left resident usually serves this one's first rows as well
			std::int32_t win0 = 0, win1 = 0;
			if (tmemWindow.Valid && tmemWindow.Buffer == state.Texture->buffer && tmemWindow.Version == state.TextureVersion &&
				tmemWindow.S0 == 0 && tmemWindow.S1 == surfW && tmemWindow.Stride == source->stride &&
				tmemWindow.MaskS == state.RepeatMaskS && tmemWindow.MaskT == 0) {
				win0 = tmemWindow.T0;
				win1 = tmemWindow.T1;
			}
			if (!perspective && (colors == nullptr || tintAlphaOnly)) {
				// Nearly every band there is. The words of the command are kept encoded, and the rows of the window
				// as a range of texel coordinates, one comparison per row
				const std::int32_t surfaceRows = sourceH;
				const auto windowRange = [surfaceRows, rowTexels](std::int32_t first, std::int32_t end) {
					const std::int32_t last = (end >= surfaceRows ? surfaceRows - 1 : end - rowTexels);
					return std::uint32_t(last >= first ? (last - first) * 32 + 32 : 0);
				};
				const std::uint32_t xEnd = std::uint32_t(qx1) << 12, xStart = std::uint32_t(qx0) << 12;
				const std::int32_t clipped = qx0 - qxLeft;
				std::uint32_t tile = std::uint32_t(CurrentTile()) << 24;
				std::int32_t rangeStart = win0 * 32;
				std::uint32_t range = windowRange(win0, win1);
				std::int32_t t = tFix, s = sFix, dsdx = dsdxFix, weight = (colors != nullptr ? colorFix[3] : 0);
				for (std::uint32_t y = std::uint32_t(rowFirst) * 4, yEnd = std::uint32_t(rowEnd) * 4; y != yEnd; y += 4) {
					const std::int32_t qt = std::clamp<std::int32_t>(fromFixed(t), 0, maxQt);
					if DEATH_UNLIKELY(std::uint32_t(qt - rangeStart) >= range) {
						// The rows only go one way, so the next window starts at this row's texels and reaches as far as
						// TMEM allows, also into the rows the next band continues with, which saves that band its first load
						const std::int32_t n0 = qt >> 5;
						if (tStep >= 0) {
							win0 = n0;
							win1 = std::min<std::int32_t>(n0 + maxRows, surfaceRows);
						} else {
							win1 = std::min<std::int32_t>(n0 + rowTexels, surfaceRows);
							win0 = std::max<std::int32_t>(win1 - maxRows, 0);
						}
						UploadWindow(rowState, 0, win0, surfW, win1);
						tile = std::uint32_t(CurrentTile()) << 24;
						rangeStart = win0 * 32;
						range = windowRange(win0, win1);
					}
					if (colors != nullptr) {
						const std::uint32_t prim = tintRgb | std::uint32_t(std::clamp<std::int32_t>(fromFixed(weight), 0, 255));
						weight += colorStep[3];
						if (prim != appliedState.PrimColor) {
							appliedState.PrimColor = prim;
							rdpq_set_prim_color(color_from_packed32(prim));
							if (TraceDrawStatistics) { stats.PrimChanges++; }
						}
					}
					const std::int32_t qdsdx = fromFixed(dsdx);
					std::int32_t qs = fromFixed(s);
					if (clipped != 0) {
						// The left edge was clipped to the screen: start the texels as far along as the edge moved
						qs += (clipped * qdsdx) >> 7;
					}
					__rdpq_texture_rectangle(xEnd | (y + 4), tile | xStart | y,
						(std::uint32_t(qs) << 16) | std::uint32_t(qt), std::uint32_t(qdsdx) << 16);
					if (TraceDrawStatistics) { stats.Rects++; }
					t += tStep;
					s += sStep;
					dsdx += dsdxStep;
				}
				return true;
			}
			for (std::int32_t row = rowFirst; row < rowEnd; row++) {
				if (perspective) {
					perspectiveAt(row, tFix, sFix, dsdxFix);
				}
				std::int32_t n0, n1;
				const std::int32_t qt = rowTexelsAt(tFix, n0, n1);
				if (n0 < win0 || n1 > win1) {
					// The next window starts at this row's texels and reaches as far along the band as TMEM allows,
					// and then on into the rows the next band continues with, which saves that band its first load
					win0 = n0;
					win1 = n1;
					std::int32_t tAhead = tFix;
					for (std::int32_t ahead = row + 1; ahead < rowEnd; ahead++) {
						tAhead = (perspective ? perspectiveT(ahead) : tAhead + tStep);
						std::int32_t a0, a1;
						rowTexelsAt(tAhead, a0, a1);
						const std::int32_t lo = std::min(win0, a0), hi = std::max(win1, a1);
						if (hi - lo > maxRows) {
							break;
						}
						win0 = lo;
						win1 = hi;
					}
					if (tStep >= 0) {
						win1 = std::min<std::int32_t>(win0 + maxRows, sourceH);
					} else {
						win0 = std::max<std::int32_t>(win1 - maxRows, 0);
					}
					UploadWindow(rowState, 0, win0, surfW, win1);
				}
				if (colors != nullptr) {
					std::uint32_t prim;
					if (tintAlphaOnly) {
						prim = tintRgb | std::uint32_t(std::clamp<std::int32_t>(fromFixed(colorFix[3]), 0, 255));
						colorFix[3] += colorStep[3];
					} else {
						prim = tintColor();
						for (std::int32_t i = 0; i < 4; i++) {
							colorFix[i] += colorStep[i];
						}
					}
					if (prim != appliedState.PrimColor) {
						rdpq_set_prim_color(color_from_packed32(prim));
						appliedState.PrimColor = prim;
						if (TraceDrawStatistics) { stats.PrimChanges++; }
					}
				}
				const std::int32_t qdsdx = fromFixed(dsdxFix);
				std::int32_t qs = fromFixed(sFix);
				if (qx0 != qxLeft) {
					// The left edge was clipped to the screen: start the texels as far along as the edge moved
					qs += ((qx0 - qxLeft) * qdsdx) >> 7;
				}
				__rdpq_texture_rectangle_raw_fx(CurrentTile(), std::uint16_t(qx0), std::uint16_t(row * 4), std::uint16_t(qx1),
					std::uint16_t(row * 4 + 4), std::uint16_t(qs), std::uint16_t(qt), std::int16_t(qdsdx), 0);
				if (TraceDrawStatistics) { stats.Rects++; }
				if (!perspective) {
					tFix += tStep;
					sFix += sStep;
					dsdxFix += dsdxStep;
				}
			}
			return true;
		}

		/**
			@brief Submits a triangle strip (arbitrary synthesized geometry), flat or gouraud

			@p colors, when given, are per-vertex floats (r,g,b,a in 0..1, the range rdpq_triangle's shade
			coefficients take); the strip is then drawn gouraud - textured only when @p textured also holds
			(the TintMix strips), untextured otherwise (a gradient has no texture to modulate). A textured
			strip shaped like the warp's bands goes out row by row instead (see SubmitRowBandStrip).
		*/
		void SubmitStripPrimitive(const DrawState& state, const float* px, const float* py, const float* pu, const float* pv,
			std::int32_t count, const float* colors, float dx, float dy, const float* pq = nullptr)
		{
			if (count == 4 && SubmitRowBandStrip(state, px, py, pu, pv, colors, dx, dy, pq)) {
				return;
			}
			const bool textured = (state.Texture != nullptr);
			// With a q per vertex (see FixedFunctionPass.h) the triangles carry it as their 1/w, normalized to the largest,
			// with the perspective correction on for them alone
			const bool perspective = (textured && pq != nullptr);
			float qScale = 1.0f;
			if (perspective) {
				float qMax = pq[0];
				for (std::int32_t i = 1; i < count; i++) {
					qMax = (pq[i] > qMax ? pq[i] : qMax);
				}
				qScale = (qMax > 0.0f ? 1.0f / qMax : 1.0f);
			}
			// One window for the whole strip is the fast path (the band pieces the effects build usually
			// sample small spans, and then the strip costs a single upload). A strip whose combined span
			// does not fit TMEM - the textured-background warp reaches across its source - is uploaded
			// PER TRIANGLE instead: each triangle covers a fraction of the span, so the pieces fit where
			// the whole never could, and the residency cache collapses the ones that repeat a window.
			// Only a single triangle that alone exceeds TMEM is still clamped, which nothing on this tier
			// draws (a rotated primitive that big would have to be a full-screen quad, and those are
			// axis-aligned and take the blit path).
			ApplyDrawState(state);
			if (TraceDrawStatistics) { stats.Strips++; }
			// The strip's window is uploaded exactly as sampled, and consecutive strips then share it
			// through the residency cache without any help: the textured-background warp tiles each band
			// into up to eight horizontal pieces and normalizes every piece's texture coordinates back
			// into ONE wrap period, so the pieces of a band ask for the identical window. Measured, that
			// is ~100 strips a frame costing ~30 uploads. Snapping the window to a full-width row band of
			// the rows that fill the budget was implemented and measured against this on the same scene,
			// on the theory that adjacent bands would share too: 196 uploads / 167 KB / 57.3 ms with it
			// against 197 / 172 KB / 57.7 ms without, i.e. nothing outside the noise, because the sharing
			// that matters was already happening. It was removed again rather than left in to load rows
			// nobody reads.
			if (textured) {
				// Texel bounds of the strip; floor/ceil by truncation (see SubmitTexturedRect), four libm
				// calls per vertex otherwise
				float minS = pu[0], maxS = pu[0], minT = pv[0], maxT = pv[0];
				for (std::int32_t i = 1; i < count; i++) {
					minS = std::min(minS, pu[i]); maxS = std::max(maxS, pu[i]);
					minT = std::min(minT, pv[i]); maxT = std::max(maxT, pv[i]);
				}
				std::int32_t winS0 = std::int32_t(minS), winT0 = std::int32_t(minT);
				std::int32_t winS1 = std::int32_t(maxS), winT1 = std::int32_t(maxT);
				if (float(winS0) > minS) { winS0--; }
				if (float(winT0) > minT) { winT0--; }
				if (float(winS1) < maxS) { winS1++; }
				if (float(winT1) < maxT) { winT1++; }
				ClampWindow(state.Texture, winS0, winT0, winS1, winT1, state.Filter == FILTER_BILINEAR);
				if (state.RepeatMaskS != 0) {
					// A wrapping window is loaded as whole rows (see UploadWindow), so that is what has to fit
					winS0 = 0;
					winS1 = state.Texture->width;
				}
				if (!WindowFits(state.Texture, winS0, winT0, winS1, winT1)) {
					// One window for the whole strip, clamped to what TMEM holds when the strip samples
					// more. Drawing it exactly was implemented and MEASURED: per-triangle windows, with a
					// four-way subdivision where a single triangle still overran, took the menu frame from
					// 120 triangles and 187 KB of uploads to 856 and 1.87 MB, and its dispatch from 49 ms
					// to 87 ms - to recover the last rows of the textured-background warp's widest bands,
					// which is a seam a texel or two deep. Not worth it at this frame rate. What did remove
					// most of the clamping was computing the TMEM pitch exactly as libdragon does (see
					// TmemPitch) instead of padding it: the band that used to warn here now fits. The warp's bands,
					// which were the strips that got here, go out row by row now (see SubmitRowBandStrip).
					const tex_format_t fmt = surface_get_format(state.Texture);
					const std::int32_t rows = std::max<std::int32_t>(TmemBudget(fmt) / TmemPitch(fmt, winS1 - AlignWindowStart(fmt, winS0)), 1);
					if (winT1 - winT0 > rows) {
						if (!warnedOversizedTriangle) {
							warnedOversizedTriangle = true;
							LOGW("A strip samples {}x{} of a {}x{} surface, more than TMEM holds; clamped to {} rows",
								winS1 - winS0, winT1 - winT0, state.Texture->width, state.Texture->height, rows);
						}
						winT1 = winT0 + rows;
					}
				}
				UploadWindow(state, winS0, winT0, winS1, winT1);
			}

			// Vertex layouts of the TRIFMT_* formats: FILL {x,y}, SHADE {x,y,r,g,b,a}, TEX {x,y,s,t,w},
			// SHADE_TEX {x,y,r,g,b,a,s,t,w}
			float verts[3][9];
			if (perspective) {
				rdpq_mode_persp(true);
			}
			for (std::int32_t i = 2; i < count; i++) {
				const std::int32_t idx[3] = { i - 2, i - 1, i };
				for (std::int32_t k = 0; k < 3; k++) {
					const std::int32_t v = idx[k];
					float* out = verts[k];
					std::int32_t n = 0;
					out[n++] = px[v] + dx;
					out[n++] = py[v] + dy;
					if (colors != nullptr) {
						out[n++] = colors[v * 4];
						out[n++] = colors[v * 4 + 1];
						out[n++] = colors[v * 4 + 2];
						out[n++] = colors[v * 4 + 3];
					}
					if (textured) {
						out[n++] = pu[v];
						out[n++] = pv[v];
						out[n++] = (perspective ? pq[v] * qScale : 1.0f);
					}
				}
				const rdpq_trifmt_t* fmt = (colors != nullptr
					? (textured ? &triFmtShadeTex[tmemCurrentSlot] : &TRIFMT_SHADE)
					: (textured ? &triFmtTex[tmemCurrentSlot] : &TRIFMT_FILL));
				rdpq_triangle(fmt, verts[0], verts[1], verts[2]);
				if (TraceDrawStatistics) { stats.Triangles++; }
			}
			if (perspective) {
				rdpq_mode_persp(false);
			}
		}

		// Maps the material's pipeline-neutral blend factors onto a blender formula. The RDP blender
		// computes P*A + M*B with a tiny mux (A in {IN_ALPHA, FOG_ALPHA, SHADE_ALPHA, 0}; B in
		// {1-A, MEM_CVG, 1, 0}), so only the alpha-over and additive families are expressible; anything
		// else falls back to alpha-over. (Notably dst*src cannot be built here at all - the lighting
		// combine encodes its multiply in the texture alpha instead, see ApplyPendingSoftwareLighting.)
		void MapBlendRdp(bool enabled, nCine::BlendingFactor src, nCine::BlendingFactor dst, DrawState& state)
		{
			if (!enabled || (src == nCine::BlendingFactor::One && dst == nCine::BlendingFactor::Zero)) {
				state.BlendEnabled = false;
				state.Blender = 0;
				return;
			}
			state.BlendEnabled = true;
			if (dst == nCine::BlendingFactor::One) {
				// (SrcAlpha, One) and (One, One) both take the alpha-scaled additive form - the blender's
				// A mux has no literal ONE, and the (One, One) materials carry alpha 1 anyway
				state.Blender = BlendAdditive;
			} else {
				state.Blender = BlendAlphaOver;
			}
		}

		// ── Per-Frame TLUT Cache ─────────────────────────────────────────────────────────────────
		//
		// The RDP resolves CI8 texels through a 256-entry RGBA5551 TLUT in the upper half of TMEM; the
		// engine's palettes are RGBA8 rows of the shared palette texture, so each row a frame samples is
		// converted once into one of these slots and referenced by the queued upload commands until the
		// frame is presented (PresentFrame waits for the RDP before slots can be rewritten). Keyed exactly
		// like the PowerVR's palette banks, so repeated draws of a row convert nothing.
		constexpr std::int32_t MaxTlutSlots = 8;
		struct alignas(16) TlutSlot
		{
			// The first four are all a draw looks at in the slots it doesn't use, and they take one line of the data cache
			const void* Palette = nullptr;
			std::int32_t Offset = 0;
			std::uint32_t Version = 0;
			std::uint32_t LastUsedFrame = 0;
			std::uint64_t PaletteHash = 0;
			std::uint32_t WriteStamp = 0;
			bool Valid = false;

			inline std::uint16_t* GetEntries() const;
		};
		RDP_DISPATCH_STATE TlutSlot tlutSlots[MaxTlutSlots];
		RDP_DISPATCH_STATE std::uint32_t tlutWriteCounter = 0;
		alignas(64) std::uint16_t tlutEntries[MaxTlutSlots][256];

		inline std::uint16_t* TlutSlot::GetEntries() const
		{
			return tlutEntries[this - tlutSlots];
		}

		const TlutSlot* AcquireTlutForRow(const RdpTexture* palette, std::int32_t paletteOffset, std::uint32_t version)
		{
			// The offset is a flat index into the palette texture and does not need to be row-aligned
			// (the gem gradients pack two palettes into a single 256-entry row)
			const std::int32_t maxOffset = (palette != nullptr
				? palette->GetWidth() * palette->GetHeight() - 256 : 0);
			if (palette == nullptr || palette->GetPixels() == nullptr ||
				paletteOffset < 0 || paletteOffset > maxOffset) {
				return nullptr;
			}

			const std::uint32_t frame = RdpDevice::GetSceneCounter();
			const std::uint32_t* source = reinterpret_cast<const std::uint32_t*>(palette->GetPixels()) + paletteOffset;
			std::int32_t victim = 0;
			std::uint32_t oldestUse = UINT32_MAX;
			for (std::int32_t i = 0; i < MaxTlutSlots; i++) {
				if (tlutSlots[i].Palette == palette && tlutSlots[i].Offset == paletteOffset && tlutSlots[i].Valid) {
					if (tlutSlots[i].Version != version) {
						// A write elsewhere in the palette texture bumped the global generation; only a
						// change to THIS row matters, and re-hashing it keeps both the converted table and
						// its TMEM copy (the WriteStamp) valid - a text run then reloads nothing at all
						if (tlutSlots[i].PaletteHash != HashPaletteRow(source)) {
							continue;
						}
						tlutSlots[i].Version = version;
					}
					tlutSlots[i].LastUsedFrame = frame;
					return &tlutSlots[i];
				}
				// A slot that is not valid has no palette either
				const std::uint32_t use = (tlutSlots[i].Palette != nullptr ? tlutSlots[i].LastUsedFrame : 0);
				if (use < oldestUse) {
					oldestUse = use;
					victim = i;
				}
			}

			TlutSlot& slot = tlutSlots[victim];
			if (TraceDrawStatistics) { stats.TlutConversions++; }
			if (slot.Valid && !RdpDevice::IsFrameRetired(slot.LastUsedFrame)) {
				if (TraceDrawStatistics) { stats.TlutEvictWaits++; }
				// Queued upload commands of a frame still in flight may DMA the victim; wait for exactly
				// that frame. Only more than MaxTlutSlots distinct rows across the in-flight window ever
				// pays this, so the stall is preferable to a per-frame arena.
				RdpDevice::WaitForFrame(slot.LastUsedFrame);
			}
			// A palette entry is a uint32 whose VALUE has red in the low byte (`color & 0xFF` is how the
			// whole engine reads them, ContentResolver included) - and the palette texture's store holds
			// those words verbatim. Extracting by value keeps this correct on the big-endian VR4300,
			// where the same words are the byte sequence a,b,g,r - exactly like the GX backend (the
			// other big-endian console) converts its TLUTs.
			std::uint16_t* entries = slot.GetEntries();
			for (std::int32_t i = 0; i < 256; i++) {
				const std::uint32_t rgba = source[i];
				entries[i] = Pack5551(std::uint8_t(rgba & 0xFF), std::uint8_t((rgba >> 8) & 0xFF),
					std::uint8_t((rgba >> 16) & 0xFF), std::uint8_t((rgba >> 24) & 0xFF));
			}
			data_cache_hit_writeback(entries, 256 * sizeof(std::uint16_t));
			slot.Palette = palette;
			slot.Offset = paletteOffset;
			slot.Version = version;
			slot.PaletteHash = HashPaletteRow(source);
			slot.LastUsedFrame = frame;
			slot.WriteStamp = ++tlutWriteCounter;
			slot.Valid = true;
			return &slot;
		}
	}

	// EffectContext deliberately has EXTERNAL linkage (namespace scope, though it is still defined only in
	// this translation unit), for the same reason as on the PVR and the GE: the effect-table struct below
	// is at namespace scope - so the backend's ShaderProgram can forward-declare it and hold a typed entry
	// pointer - and names EffectContext in a member type.
	// ── Fixed-Function Quad Effects ──────────────────────────────────────────────────────────────
	//
	// The quad-family effects are expressed as FixedFunctionPass descriptors handed to this EffectContext -
	// the structural contract documented in FixedFunctionPass.h, implemented here against the rdpq
	// submission helpers above. The per-effect functions themselves are GENERATED from the shaders'
	// fixed_function blocks by the ShaderCompiler (Shaders/Generated/RdpGeneratedEffects.h, included
	// below), so this file contains no effect-specific code at all. The transpiler rejects ModulateX4 and
	// LumaRamp for this target (the combiner has no x4 output scale and no per-texel channel arithmetic).

	struct EffectContext
	{
		// Matches the GX/GU capacity: the RDP takes a strip of any length as triangles, so nothing here
		// needs the geometry split into small pieces
		static constexpr std::int32_t MaxStripVertices = 16;

		// Decoded instance data of the draw being dispatched (the documented contract)
		const float* InstanceColor;
		float TexelW;
		float TexelH;
		bool Batched;

		// The RDP state the material resolved to, and the current instance's corner arrays (already in
		// screen pixels and texel-space texture coordinates)
		const DrawState* Material;
		const float* Px;
		const float* Py;
		const float* Pu;
		const float* Pv;
		const float* TexRect;

		// Pre-clip quad geometry (the quad_origin/quad_axis_* built-ins), the program (for resolved
		// uniforms) and the conversion from the shader's normalized texture space into texel coordinates
		float OriginX, OriginY;
		float AxisXx, AxisXy;
		float AxisYx, AxisYy;
		const RdpShaderProgram* Program;
		float UvScaleU, UvScaleV;

		// The strip builder scratch; colours stay clamped floats because rdpq_triangle takes its shade
		// coefficients in 0..1 (identical float inputs produce identical coefficients)
		float StripX[MaxStripVertices];
		float StripY[MaxStripVertices];
		float StripU[MaxStripVertices];
		float StripV[MaxStripVertices];
		float StripColor[MaxStripVertices][4];
		// The q of a strip in perspective (see SetStripVertexQ()), for the next submitted strip only
		float StripQ[MaxStripVertices];
		bool StripHasQ = false;

		// The pending merged quad (see SubmitQuad): the first pass's descriptor and the running sum of
		// every pass's colour accumulated into it
		FixedFunctionPass PendingPass;
		float PendingRgb[3] = { 0.0f, 0.0f, 0.0f };
		bool HasPending = false;

		// The last pass a shaded strip was submitted with and the state it folded into (see SubmitStripShaded)
		FixedFunctionPass StripPass;
		DrawState StripState;
		bool HasStripState = false;

		const float* Color() const { return InstanceColor; }
		float TexelWidth() const { return TexelW; }
		float TexelHeight() const { return TexelH; }
		bool IsBatched() const { return Batched; }

		float QuadOriginX() const { return OriginX; }
		float QuadOriginY() const { return OriginY; }
		float QuadAxisXx() const { return AxisXx; }
		float QuadAxisXy() const { return AxisXy; }
		float QuadAxisYx() const { return AxisYx; }
		float QuadAxisYy() const { return AxisYy; }

		bool HasUniform(const char* name) const
		{
			return (Program->ResolveUniform(name) != nullptr);
		}
		void LoadUniform(const char* name, float* out, std::int32_t floatCount) const
		{
			// An unresolved name leaves the caller's zeros in place - blocks guard with has_uniform()
			const std::uint8_t* bytes = Program->ResolveUniform(name);
			if (bytes != nullptr) {
				std::memcpy(out, bytes, std::size_t(floatCount) * sizeof(float));
			}
		}

		void SetStripVertexPosition(std::int32_t i, float x, float y)
		{
			if (std::uint32_t(i) < std::uint32_t(MaxStripVertices)) {
				StripX[i] = x;
				StripY[i] = y;
			}
		}
		void SetStripVertexUv(std::int32_t i, float u, float v)
		{
			if (std::uint32_t(i) < std::uint32_t(MaxStripVertices)) {
				StripU[i] = u * UvScaleU;
				StripV[i] = v * UvScaleV;
			}
		}
		void SetStripVertexColor(std::int32_t i, float r, float g, float b, float a)
		{
			if (std::uint32_t(i) < std::uint32_t(MaxStripVertices)) {
				StripColor[i][0] = Saturate(r);
				StripColor[i][1] = Saturate(g);
				StripColor[i][2] = Saturate(b);
				StripColor[i][3] = Saturate(a);
			}
		}
		void SetStripVertexQ(std::int32_t i, float q)
		{
			if (std::uint32_t(i) < std::uint32_t(MaxStripVertices)) {
				StripQ[i] = q;
				StripHasQ = true;
			}
		}

		// Whether a UV span can be mapped onto the screen at all (a zero texRect has no scale)
		bool HasTexelStep() const { return TexRect[0] != 0.0f && TexRect[2] != 0.0f; }
		// Maps a span in the sprite's UV space onto the quad's on-screen extent - the texel step the
		// Outline ring taps use. The corners are already in screen space, so the result is a screen-space
		// displacement.
		float TexelToScreenX(float uvSpan) const { return (Px[0] - Px[2]) * (uvSpan / TexRect[0]); }
		float TexelToScreenY(float uvSpan) const { return (Py[1] - Py[0]) * (uvSpan / TexRect[2]); }
		// The documented texel_size() built-in of the fixed_function contract: the Outline shader family
		// carries the sprite's UV-space texel size in its instance color.xy (exactly like the GLSL derives
		// its tap offsets), folded through the screen-space conversion above
		float TexelStepX() const { return TexelToScreenX(InstanceColor[0]); }
		float TexelStepY() const { return TexelToScreenY(InstanceColor[1]); }

		/*
			Folds a pass descriptor into a copy of the material state. Unlike the GE - which has no
			post-texture additive term and expands an offset colour into a second silhouette draw - the
			combiner's D slot takes the ENV register, so every pass stays ONE primitive:

			  Modulate            (TEX0-0)*PRIM + 0        [+ ENV when the pass carries an offset colour]
			                      above a gain of 1.0: (PRIM-ENV)*TEX0 + TEX0, see #CombGain
			  Silhouette          RGB = PRIM, A = TEX0*PRIM  (an offset is a constant added to a constant,
			                      so it folds into PRIM on the CPU)
			  TintMix             (PRIM-TEX0)*PRIM_A + TEX0, opaque result, one cycle
			  ModulateX2          Modulate with the colour doubled
		*/
		void ApplyPassToState(DrawState& state, const FixedFunctionPass& pass, const float* rgb) const
		{
			if (pass.TextureRepeat && state.Texture != nullptr && state.RepeatMaskS == 0) {
				// A wrap mask is a power-of-two width; anything else keeps the clamped window (and the
				// unwrapped coordinates then sample its edge, which no shipped texture provokes). A mask
				// the texture's own wrap mode already set (see ResolveTextureState) stays.
				state.RepeatMaskS = WrapMask(state.Texture->width);
			}
			switch (pass.Blend) {
				case FixedFunctionPass::BlendMode::Additive:
					state.BlendEnabled = true;
					state.Blender = BlendAdditive;
					break;
				case FixedFunctionPass::BlendMode::Opaque:
					state.BlendEnabled = false;
					state.Blender = 0;
					break;
				case FixedFunctionPass::BlendMode::Alpha:
					state.BlendEnabled = true;
					state.Blender = BlendAlphaOver;
					break;
				default:
					break;		// The material's own blending
			}

			// The accumulated colour of the merged passes (see SubmitQuad) rather than this pass's own,
			// and the pass alpha alongside it
			float color[4] = { rgb[0], rgb[1], rgb[2], pass.Color[3] };
			if (pass.Tev == FixedFunctionPass::TevPreset::ModulateX2) {
				color[0] *= 2.0f;
				color[1] *= 2.0f;
				color[2] *= 2.0f;
			}
			/*
				A gain above 1.0 cannot ride PRIM alone (a colour register holds 0..1), so it goes out on
				#CombGain, whose output clamp is what saturates the bright end - the saturation the other
				consoles get from their framebuffer and the RDP's blender cannot give at all.

				That clamp only reaches to #MaxCombinerResult though, so the gain is capped there FIRST,
				per channel. Per channel rather than by scaling the whole colour down: a channel already
				within the ceiling then keeps its exact gain and only the ones that ask for more are
				limited, so the brightest texels of the sprite still saturate to the same white the
				reference does, and only the mid-tones of an over-range channel come out less extreme.
				Scaling uniformly would have kept the mid-tone hue exactly but darkened every channel to
				do it, including the ones the hardware could have rendered correctly.

				Without the cap this was the bug that made bright colorized text change colour: a gain of
				2.1 doubled a bright texel's 255 into 510, which wraps to 0 - so a red-leaning near-white
				glyph (2.1, 1.02, 1.02) came out CYAN, its red channel black and its other two clamped to full.
			*/
			const float offsetHeadroom[3] = {
				pass.HasOffsetColor ? Saturate(pass.OffsetColor[0]) : 0.0f,
				pass.HasOffsetColor ? Saturate(pass.OffsetColor[1]) : 0.0f,
				pass.HasOffsetColor ? Saturate(pass.OffsetColor[2]) : 0.0f
			};
			for (std::int32_t i = 0; i < 3; i++) {
				// An offset colour is added by the same cycle, so it spends the same budget
				const float ceiling = MaxCombinerResult - offsetHeadroom[i];
				if (color[i] > ceiling) {
					color[i] = (ceiling > 0.0f ? ceiling : 0.0f);
				}
			}
			state.EnvColor = 0;
			if (state.Texture == nullptr) {
				state.Combiner = CombFlat;
			} else {
				switch (pass.Tev) {
					case FixedFunctionPass::TevPreset::Silhouette:
						state.Combiner = CombSilhouette;
						if (pass.HasOffsetColor) {
							// PRIM + ENV would need two adds; both are flat constants, so they fold here
							color[0] += pass.OffsetColor[0];
							color[1] += pass.OffsetColor[1];
							color[2] += pass.OffsetColor[2];
						}
						break;
					case FixedFunctionPass::TevPreset::TintMix:
						state.Combiner = CombTintMix;
						break;
					default:	// Modulate, and ModulateX2 with its colour doubled above
						if (pass.HasOffsetColor) {
							// The offset rides ENV in the combiner's D slot. #CombGain needs that slot for the
							// texel, so with an offset the gain saturates at 1.0 instead (PRIM clamps when it is
							// packed). The bright end still matches, because gain + offset is above 1.0 there and
							// saturates either way; only the mid-tones of such a channel come out darker.
							state.Combiner = CombModulateOffset;
							state.EnvColor = PackRgba(QuantizeChannel(pass.OffsetColor[0]),
								QuantizeChannel(pass.OffsetColor[1]), QuantizeChannel(pass.OffsetColor[2]), 0);
						} else if (color[0] > 1.0f || color[1] > 1.0f || color[2] > 1.0f) {
							// 1 + PRIM - ENV per channel, one of the two always 0
							state.Combiner = CombGain;
							std::uint8_t shortfall[3];
							for (std::int32_t i = 0; i < 3; i++) {
								shortfall[i] = QuantizeChannel(1.0f - color[i]);
								color[i] -= 1.0f;
							}
							state.EnvColor = PackRgba(shortfall[0], shortfall[1], shortfall[2], 0);
						} else {
							state.Combiner = CombModulate;
						}
						break;
				}
			}
			state.PrimColor = PackColor(color);
		}

		/*
			Submits one pass over the current instance's quad.

			Passes over the same geometry are ACCUMULATED here instead of being submitted one by one,
			because the RDP's blender wraps on overflow instead of clamping - libdragon documents its own
			RDPQ_BLENDER_ADDITIVE as "mostly broken" for exactly that reason. The split-multiplier idiom
			(Colorized: several additive passes whose sum the framebuffer is expected to saturate) is
			therefore unsubmittable pass by pass on this hardware: a sum above 1.0 wraps towards black and
			the glyph comes out a wrong hue, which is what per-glyph rainbow text looked like.

			Each pass's colour is SATURATED into [0,1] before it is added, because that is what submitting
			it separately would have done: a pass colour reaches the hardware through a register that
			holds 0..1, so the split-multiplier idiom above relies on each pass contributing
			clamp(gain - i, 0, 1) and the sum being min(gain, passes) - which is gain, by construction of
			the pass count. Adding the RAW values instead computes passes*gain - (0+1+..) and is not the
			same number at all: a glyph asking for gain (2.1, 1.02, 1.02) - a near-white with a red lean -
			summed raw to (3.3, 0.06, 0.06) and came out pure red, which is what made colorized menu text
			a saturated rainbow instead of the muted tones it asks for.

			Merging is otherwise algebraically EXACT, not an approximation. With a = texel.a * pass.a, pass 0 (over
			the material's alpha blend) contributes a*P0 + dst*(1 - a) and every additive pass after it
			a*Pi with no further attenuation of dst, so the total is

				a*(P0 + P1 + ... ) + dst*(1 - a)

			which is one alpha-blended draw whose colour is the SUM. The sum then reaches the hardware
			through PRIM (up to 1.0) or through the gain combiner (#CombGain), where the
			combiner's clamp provides the saturation the blender cannot - but only up to
			#MaxCombinerResult, past which the combiner wraps to black just like the blender does, so
			ApplyPassToState caps the sum there per channel before it is packed. Only geometrically
			identical passes merge - the Outline ring taps displace each pass by ScreenOffset and keep
			their own draws - and only ones sharing the whole non-colour pass state.

			A pass whose own blend is Additive with nothing before it to merge into still goes out on the
			additive blender and can still wrap; TODO if a glow over a bright background ever shows it
			(the shield and mask families add small amounts over mostly dark scenes).
		*/
		void SubmitQuad(const FixedFunctionPass& pass)
		{
			if (HasPending && pass.Blend == FixedFunctionPass::BlendMode::Additive && CanMergeInto(pass)) {
				PendingRgb[0] += Saturate(pass.Color[0]);
				PendingRgb[1] += Saturate(pass.Color[1]);
				PendingRgb[2] += Saturate(pass.Color[2]);
				return;
			}
			FlushPendingQuad();
			PendingPass = pass;
			PendingRgb[0] = Saturate(pass.Color[0]);
			PendingRgb[1] = Saturate(pass.Color[1]);
			PendingRgb[2] = Saturate(pass.Color[2]);
			HasPending = true;
		}

		/** @brief Whether two passes are the same in every field (bit for bit, like everything ApplyPassToState() reads) */
		static bool SamePass(const FixedFunctionPass& a, const FixedFunctionPass& b)
		{
			return (SameBits<4>(a.Color, b.Color) && SameBits<3>(a.OffsetColor, b.OffsetColor) &&
				SameBits<2>(a.ScreenOffset, b.ScreenOffset) && SameBits<1>(&a.LumaGain, &b.LumaGain) &&
				a.HasOffsetColor == b.HasOffsetColor && a.TextureRepeat == b.TextureRepeat &&
				a.Blend == b.Blend && a.Tev == b.Tev);
		}

		/** @brief Whether @p pass differs from the pending one only in the colour that is being accumulated */
		bool CanMergeInto(const FixedFunctionPass& pass) const
		{
			return (pass.Tev == PendingPass.Tev && pass.HasOffsetColor == PendingPass.HasOffsetColor &&
				pass.Color[3] == PendingPass.Color[3] && pass.LumaGain == PendingPass.LumaGain &&
				pass.ScreenOffset[0] == PendingPass.ScreenOffset[0] &&
				pass.ScreenOffset[1] == PendingPass.ScreenOffset[1] &&
				pass.OffsetColor[0] == PendingPass.OffsetColor[0] &&
				pass.OffsetColor[1] == PendingPass.OffsetColor[1] &&
				pass.OffsetColor[2] == PendingPass.OffsetColor[2]);
		}

		/** @brief Submits the accumulated quad, if any (called before any other submission and at the end of the instance) */
		void FlushPendingQuad()
		{
			if (!HasPending) {
				return;
			}
			HasPending = false;
			DrawState state = *Material;
			ApplyPassToState(state, PendingPass, PendingRgb);
			SubmitQuadPrimitive(state, Px, Py, Pu, Pv, PendingPass.ScreenOffset[0], PendingPass.ScreenOffset[1]);
		}

		// Textured strip out of the builder scratch: the pass's flat colour over the material state
		void SubmitStrip(const FixedFunctionPass& pass, std::int32_t count)
		{
			const bool hasQ = StripHasQ;
			StripHasQ = false;
			if (count > MaxStripVertices) {
				count = MaxStripVertices;
			}
			if (count < 3) {
				return;
			}
			FlushPendingQuad();
			DrawState state = *Material;
			ApplyPassToState(state, pass, pass.Color);
			SubmitStripPrimitive(state, StripX, StripY, StripU, StripV, count, nullptr,
				pass.ScreenOffset[0], pass.ScreenOffset[1], (hasQ ? StripQ : nullptr));
		}

		// Shaded (per-vertex-colour) strip out of the builder scratch: UNTEXTURED - a gradient has no
		// texture to modulate - unless the pass's TEV preset consumes the texel as well (TintMix), in
		// which case the strip keeps its texture and its UVs, with the tint per vertex in SHADE
		void SubmitStripShaded(const FixedFunctionPass& pass, std::int32_t count)
		{
			const bool hasQ = StripHasQ;
			StripHasQ = false;
			if (count > MaxStripVertices) {
				count = MaxStripVertices;
			}
			if (count < 3) {
				return;
			}
			FlushPendingQuad();
			// The warp submits its ~40 bands with one and the same pass, which folds into the same state every time
			DrawState state;
			if (HasStripState && SamePass(pass, StripPass)) {
				state = StripState;
			} else {
				state = *Material;
				ApplyPassToState(state, pass, pass.Color);
				StripPass = pass;
				StripState = state;
				HasStripState = true;
			}
			if (pass.Tev == FixedFunctionPass::TevPreset::TintMix && state.Texture != nullptr) {
				state.Combiner = CombShadeTintMix;
				SubmitStripPrimitive(state, StripX, StripY, StripU, StripV, count, &StripColor[0][0],
					pass.ScreenOffset[0], pass.ScreenOffset[1], (hasQ ? StripQ : nullptr));
			} else {
				state.Texture = nullptr;
				state.Tlut = nullptr;
				state.Combiner = CombShade;
				SubmitStripPrimitive(state, StripX, StripY, nullptr, nullptr, count, &StripColor[0][0],
					pass.ScreenOffset[0], pass.ScreenOffset[1]);
			}
		}
	};
}

// The per-effect functions themselves are GENERATED: the ShaderCompiler transpiles each shader's
// fixed_function block into C++ over the EffectContext defined above (the type name itself is the
// "using EffectContext = ...;" alias the header expects - the anonymous namespace above is the same
// namespace the header's payload reopens within this translation unit). Included at global scope
// because the header opens nCine::RHI::RDP itself. Programs with no fixed_function block are absent
// from its table and their draws are skipped with a one-time warning, exactly as on the other
// consoles.
#include "../../../../Shaders/Generated/RdpGeneratedEffects.h"

namespace nCine::RHI::RDP
{
	const FixedFunctionGeneratedEffect* RdpDevice::FindGeneratedEffect(const char* program, const char* variant)
	{
		// A linear scan is fine - the lookup runs once per program load, not per draw
		for (std::size_t i = 0; i < FixedFunctionGeneratedEffectCount; i++) {
			const FixedFunctionGeneratedEffect& e = FixedFunctionGeneratedEffects[i];
			if (std::strcmp(e.Program, program) == 0 && std::strcmp(e.Variant, variant) == 0) {
				return &e;
			}
		}
		return nullptr;
	}

	bool RdpDevice::IsPlainSpriteEffect(const FixedFunctionGeneratedEffect* effect)
	{
		if (effect == nullptr || effect->Fn == nullptr || effect->Intrinsic != FixedFunctionIntrinsic::None ||
			effect->UsesOffsetColor || effect->Requirements != FixedFunctionRequirements::SamplesTexture) {
			return false;
		}
		// The body is keyed by the program that DEFINES it, which the generator's sharing then hands to
		// every program compiling to the same code (see the declaration)
		const FixedFunctionGeneratedEffect* plain = FindGeneratedEffect("DefaultBatchedSpritesNoTexture", "");
		return (plain != nullptr && effect->Fn == plain->Fn);
	}

	RdpDevice::BlendingState RdpDevice::_blending;
	RdpDevice::DepthTestState RdpDevice::_depthTest;
	RdpDevice::CullFaceState RdpDevice::_cullFace;
	RDP_DISPATCH_STATE RdpDevice::ScissorState RdpDevice::_scissor;
	RDP_DISPATCH_STATE Recti RdpDevice::_viewport(0, 0, 0, 0);
	Colorf RdpDevice::_clearColor(0.0f, 0.0f, 0.0f, 1.0f);

	RDP_DISPATCH_STATE RdpShaderProgram* RdpDevice::_currentProgram = nullptr;
	RDP_DISPATCH_STATE const RdpTexture* RdpDevice::_boundTextures[RdpDevice::MaxTextureUnits] = {};
	RDP_DISPATCH_STATE RdpDevice::UniformRange RdpDevice::_boundUniformRanges[RdpDevice::MaxUniformBindings] = {};
	RDP_DISPATCH_STATE RdpRenderTarget* RdpDevice::_currentRenderTarget = nullptr;
	RDP_DISPATCH_STATE const float* RdpDevice::_hostVertices = nullptr;

	RDP_DISPATCH_STATE bool RdpDevice::_rdpInitialized = false;
	std::int32_t RdpDevice::_logicalWidth = ScreenWidth;
	std::int32_t RdpDevice::_logicalHeight = ScreenHeight;
	std::int32_t RdpDevice::_sceneWidth = 0;
	std::int32_t RdpDevice::_sceneHeight = 0;
	RDP_DISPATCH_STATE std::uint32_t RdpDevice::_sceneCounter = 0;

	RDP_DISPATCH_STATE RdpTexture* RdpDevice::_paletteTexture = nullptr;
	std::uint32_t RdpDevice::_paletteGeneration = 1;

	std::vector<RdpDevice::PendingSoftwareLight> RdpDevice::_pendingSoftwareLights;

	namespace
	{
		// One rspq syncpoint per presented frame, so IsFrameRetired() answers "has the RDP executed
		// everything frame N enqueued" exactly instead of assuming an in-flight depth from the display
		// buffer count. The ring is small: the display pacing never keeps more than a frame or two in
		// flight, and an overflow (which would need the RDP to fall that many frames behind) retires the
		// oldest entry by waiting on it.
		constexpr std::int32_t MaxPendingFrameSyncpoints = 4;
		struct FrameSyncpoint
		{
			std::uint32_t Frame;
			rspq_syncpoint_t Syncpoint;
		};
		FrameSyncpoint pendingFrameSyncpoints[MaxPendingFrameSyncpoints];
		std::int32_t pendingFrameSyncpointCount = 0;
		// Highest frame number known retired; every frame at or below it is safe to rewrite against
		std::int64_t lastRetiredFrame = -1;

		void RetireFrameSyncpoints(std::int32_t upTo)
		{
			std::int32_t retired = 0;
			while (retired < upTo) {
				lastRetiredFrame = pendingFrameSyncpoints[retired].Frame;
				retired++;
			}
			if (retired > 0) {
				for (std::int32_t i = retired; i < pendingFrameSyncpointCount; i++) {
					pendingFrameSyncpoints[i - retired] = pendingFrameSyncpoints[i];
				}
				pendingFrameSyncpointCount -= retired;
			}
		}

		// The display buffer the frame renders into, acquired at the frame's first draw and handed back
		// by rdpq_detach_show() at present
		RDP_DISPATCH_STATE surface_t* screenSurface = nullptr;
		// Which surface the RDP is attached to, so a target switch only detaches/attaches when it really
		// changes (nullptr target = the screen)
		RDP_DISPATCH_STATE const RdpRenderTarget* attachedTarget = nullptr;
		RDP_DISPATCH_STATE bool rdpAttached = false;

		// The projection*view product of the last dispatch and the version of the camera uniforms it was computed
		// from (see RdpDevice::ResolveProjView())
		RDP_DISPATCH_STATE float cachedPv[16] = {};
		RDP_DISPATCH_STATE std::uint32_t cachedPvVersion = 0;

		/*
			Where on the stack a dispatch runs, as a place in the data cache.

			The data cache is 8 KB and direct-mapped: two addresses a multiple of 8 KB apart evict each other.
			Whether the stack frames of the draw loops shared lines with the statics they use (the RDP state,
			libdragon's write pointer) depended on the link and on how deep the caller was, the same build drew
			the same frame in 16.5 to 20.2 ms. So the dispatch is entered at a fixed place of the cache, chosen
			once to avoid those statics (see RdpDevice::Dispatch()).
		*/
		constexpr std::uint32_t DataCacheSize = 8192;
		constexpr std::uint32_t DataCacheLineSize = 16;
		// How far below its entry the frames of a dispatch and of everything it calls reach (the effects of the sky
		// are the deepest), and how much of the caller's frame above it belongs to the loop as well (its arguments)
		constexpr std::uint32_t DispatchStackDepth = 0xB40;
		constexpr std::uint32_t DispatchStackHeadroom = 0x40;
		// Offset into the data cache at which the dispatch is entered
		RDP_DISPATCH_STATE std::uint32_t dispatchStackPlace = 0;

		// libdragon's sync tracking, which every RDP command reads and updates; it is internal to the library, so
		// only its address is taken
		extern std::uint8_t RdpqTracking[] __asm__("rdpq_tracking");
		constexpr std::size_t RdpqTrackingSize = 16;

		constexpr std::uint32_t DataCacheLineCount = DataCacheSize / DataCacheLineSize;

		// Marks the lines of the data cache an object lies on
		void MarkDataCacheLines(std::uint8_t* busy, const void* object, std::size_t size)
		{
			const std::uintptr_t first = std::uintptr_t(object) / DataCacheLineSize;
			const std::uintptr_t last = (std::uintptr_t(object) + size - 1) / DataCacheLineSize;
			for (std::uintptr_t line = first; line <= last; line++) {
				busy[line % DataCacheLineCount] = 1;
			}
		}

		// Marks the lines of the state above that the draw loops keep coming back to, and of libdragon's
		void MarkDispatchState(std::uint8_t* busy)
		{
			const auto mark = [busy](const void* object, std::size_t size) {
				MarkDataCacheLines(busy, object, size);
			};
			mark(&tmemWindow, sizeof(tmemWindow));
			mark(tmemSlots, sizeof(tmemSlots));
			mark(&tmemCurrentSlot, sizeof(tmemCurrentSlot));
			mark(&tmemNeedsSync, sizeof(tmemNeedsSync));
			mark(&tmemImageBuffer, sizeof(tmemImageBuffer));
			mark(&tmemTlut, sizeof(tmemTlut));
			mark(&tmemTlutStamp, sizeof(tmemTlutStamp));
			mark(&tmemImageFmt, sizeof(tmemImageFmt));
			mark(&tmemImageWidth, sizeof(tmemImageWidth));
			mark(&tmemImageHeight, sizeof(tmemImageHeight));
			mark(&tmemImageStride, sizeof(tmemImageStride));
			mark(&tmemLoader, sizeof(tmemLoader));
			mark(triFmtTex, sizeof(triFmtTex));
			mark(triFmtShadeTex, sizeof(triFmtShadeTex));
			mark(&appliedState, sizeof(appliedState));
			mark(&appliedStateValid, sizeof(appliedStateValid));
			mark(&appliedBlendOn, sizeof(appliedBlendOn));
			mark(&appliedAlphaCompare, sizeof(appliedAlphaCompare));
			mark(&modeBaseDirty, sizeof(modeBaseDirty));
			mark(&drawingToTarget, sizeof(drawingToTarget));
			mark(appliedScissor, sizeof(appliedScissor));
			mark(&uniformTexelRun, sizeof(uniformTexelRun));
			mark(&tlutWriteCounter, sizeof(tlutWriteCounter));
			mark(&screenSurface, sizeof(screenSurface));
			mark(&attachedTarget, sizeof(attachedTarget));
			mark(&rdpAttached, sizeof(rdpAttached));
			mark(&rspq_cur_pointer, sizeof(rspq_cur_pointer));
			mark(&rspq_cur_sentinel, sizeof(rspq_cur_sentinel));
			mark(RdpqTracking, RdpqTrackingSize);
			mark(tlutSlots, sizeof(tlutSlots));
		}

		// Chooses the place of the dispatch in the data cache: the one whose stretch holds the fewest of the marked
		// lines, which is none of them as long as they leave a gap that wide among the 512
		void ChooseDispatchStackPlace(const std::uint8_t* busy)
		{
			constexpr std::uint32_t LineCount = DataCacheLineCount;
			constexpr std::uint32_t Span = (DispatchStackDepth + DispatchStackHeadroom) / DataCacheLineSize;
			std::uint32_t count = 0;
			for (std::uint32_t i = 0; i < Span; i++) {
				count += busy[i];
			}
			std::uint32_t bestStart = 0, bestCount = count;
			for (std::uint32_t start = 1; start < LineCount && bestCount > 0; start++) {
				count += busy[(start + Span - 1) % LineCount];
				count -= busy[start - 1];
				if (count < bestCount) {
					bestCount = count;
					bestStart = start;
				}
			}
			dispatchStackPlace = ((bestStart + DispatchStackDepth / DataCacheLineSize) % LineCount) * DataCacheLineSize;
		}

		// The RDP's own performance counters - how many RCP cycles (62.5 MHz) it has been running, how many of
		// them its pipeline was busy drawing, and how many it spent loading TMEM - and the status register they are
		// cleared through: the four registers libultra's osDpGetCounters() reads. 24 bits each, so they span about
		// 268 ms, which is more than a frame ever takes once a level runs. Uncached KSEG1 addresses.
		volatile std::uint32_t* const DpcStatusRegister = reinterpret_cast<volatile std::uint32_t*>(0xA410000C);
		volatile std::uint32_t* const DpcClockRegister = reinterpret_cast<volatile std::uint32_t*>(0xA4100010);
		volatile std::uint32_t* const DpcPipeBusyRegister = reinterpret_cast<volatile std::uint32_t*>(0xA4100018);
		volatile std::uint32_t* const DpcTmemBusyRegister = reinterpret_cast<volatile std::uint32_t*>(0xA410001C);
		// Written to the status register: bits 6 to 9 clear the TMEM, pipe, command buffer and clock counters,
		// and leaving every other bit zero leaves the rest of the RDP's state as it is
		constexpr std::uint32_t DpcClearCounters = 0x03C0;
		constexpr std::uint32_t DpcCounterMask = 0x00FFFFFF;
		constexpr float RcpCyclesPerMillisecond = 62500.0f;
		// Whether the counters have been cleared since the performance metrics were last switched on - until then
		// they hold everything since boot, which is not one frame
		bool dpcCountersArmed = false;

		void ReportRdpCounters()
		{
			if (!FrameStatistics::IsEnabled()) {
				dpcCountersArmed = false;
				return;
			}

			// The RDP runs up to a frame behind the CPU, so a present does not split its work exactly between two
			// frames - but each reading still covers one frame's worth of it, and the average over the snapshot
			// interval comes out right
			const std::uint32_t clock = *DpcClockRegister & DpcCounterMask;
			const std::uint32_t pipeBusy = *DpcPipeBusyRegister & DpcCounterMask;
			const std::uint32_t tmemBusy = *DpcTmemBusyRegister & DpcCounterMask;
			*DpcStatusRegister = DpcClearCounters;

			// An emulator that does not model the counters leaves the clock at zero, and reporting zeros from it
			// would claim an idle RDP
			if (dpcCountersArmed && clock != 0) {
				FrameStatistics::AddCounter("RDP", float(pipeBusy) / RcpCyclesPerMillisecond, FrameStatistics::Unit::Milliseconds);
				FrameStatistics::AddCounter("TMEM", float(tmemBusy) / RcpCyclesPerMillisecond, FrameStatistics::Unit::Milliseconds);
			}
			dpcCountersArmed = true;
		}

		// Blocks until the VI releases a buffer, which is also what paces the frame. The wait is where a frame the
		// RDP has not finished yet shows up on the CPU side, so it is reported apart from the draw it happens in.
		surface_t* AcquireScreenSurface()
		{
			const bool timed = (TraceDrawStatistics || FrameStatistics::IsEnabled());
			const std::uint32_t waitStart = (timed ? std::uint32_t(get_ticks()) : 0);
			surface_t* surface = display_get();
			if (timed) {
				const std::uint32_t waitTicks = std::uint32_t(get_ticks()) - waitStart;
				if (TraceDrawStatistics) {
					traceDisplayTicks += waitTicks;
				}
				FrameStatistics::AddCounter("VI wait", float(waitTicks) * (1000.0f / float(TICKS_PER_SECOND)),
					FrameStatistics::Unit::Milliseconds);
			}
			return surface;
		}
	}

	void RdpDevice::TraceStoreRebuild(std::uint32_t bytes, bool isBake)
	{
		if (TraceDrawStatistics) {
			if (isBake) { stats.BakeRebuilds++; } else { stats.StoreRefreshes++; }
			stats.StoreWritebackBytes += bytes;
		}
	}

	bool RdpDevice::IsFrameRetired(std::uint32_t frame)
	{
		if (std::int64_t(frame) <= lastRetiredFrame) {
			return true;
		}
		// Advance retirement lazily off the pending syncpoints (a cheap check, no stall)
		std::int32_t passed = 0;
		while (passed < pendingFrameSyncpointCount && rspq_syncpoint_check(pendingFrameSyncpoints[passed].Syncpoint)) {
			passed++;
		}
		RetireFrameSyncpoints(passed);
		return (std::int64_t(frame) <= lastRetiredFrame);
	}

	void RdpDevice::WaitForFrame(std::uint32_t frame)
	{
		if (IsFrameRetired(frame)) {
			return;
		}
		for (std::int32_t i = 0; i < pendingFrameSyncpointCount; i++) {
			if (pendingFrameSyncpoints[i].Frame >= frame) {
				// Waiting on this frame's own syncpoint retires it and everything before it
				rspq_syncpoint_wait(pendingFrameSyncpoints[i].Syncpoint);
				RetireFrameSyncpoints(i + 1);
				return;
			}
		}
		// The frame being built has no syncpoint yet - drain everything enqueued so far. Its stamp stays
		// "not retired" (more of its commands may follow), but the conflicting reads are gone.
		rspq_wait();
		RetireFrameSyncpoints(pendingFrameSyncpointCount);
	}

	// ── Hang Report ──────────────────────────────────────────────────────────────────────────────

	namespace
	{
		/*
			A command the RDP chokes on does not fault: the chip stops, its status still busy, and everything
			waiting for it waits for good. libdragon notices when one of its wait loops times out (200 ms) and
			shows the RSP's state, but the RDP commands it stopped on go only to the debug log - a flashcart
			without USB has nowhere to send it, and the emulators do not reproduce these hangs at all. So the VI
			interrupt watches the RDP itself: once it has not moved on by a single command for HangTimeoutMs while
			busy - many times what any one primitive of this game takes, even full-screen - the frame on the TV
			is replaced by the RDP's registers, the state commands it was last sent and the command words around
			the point it stopped at, and the console halts there. A photo of that screen is the whole report.
		*/
		constexpr std::uint32_t HangTimeoutMs = 100;
		std::uint32_t hangLastCurrent = 0;
		std::uint64_t hangSince = 0;

		/** @brief Writes @p value as @p digits lowercase hex digits, returns the end */
		char* WriteHex(char* out, std::uint64_t value, std::int32_t digits)
		{
			static const char Hex[] = "0123456789abcdef";
			for (std::int32_t i = digits - 1; i >= 0; i--) {
				out[i] = Hex[value & 15];
				value >>= 4;
			}
			return out + digits;
		}

		/** @brief Writes a NUL-terminated @p text, returns the end */
		char* WriteText(char* out, const char* text)
		{
			while (*text != '\0') {
				*out++ = *text++;
			}
			return out;
		}

		/** @brief Size in 64-bit words of the RDP command that starts with @p word */
		std::uint32_t RdpCommandWords(std::uint64_t word)
		{
			const std::uint32_t op = std::uint32_t(word >> 56) & 0x3F;
			if (op >= 0x08 && op <= 0x0F) {
				// Triangles: the edge coefficients, then shade, texture and depth coefficients as the opcode says
				return 4 + ((op & 0x04) != 0 ? 8 : 0) + ((op & 0x02) != 0 ? 8 : 0) + ((op & 0x01) != 0 ? 2 : 0);
			}
			// Textured rectangles carry their texture coordinates in a second word
			return (op == 0x24 || op == 0x25 ? 2 : 1);
		}

		[[noreturn]] void ReportRdpHang(std::uint32_t status, std::uint32_t current)
		{
			// Nobody feeds the audio interface any more; stopped, it cannot keep repeating its last buffer
			*reinterpret_cast<volatile std::uint32_t*>(0xA4500008) = 0;
			// The logger is not safe to call from an interrupt; a raw write still reaches the log channels
			static const char Message[] = "RDP hang detected, the report is on the screen\n";
			::write(STDERR_FILENO, Message, sizeof(Message) - 1);

			const std::uint32_t start = *DP_START, end = *DP_END;
			const std::uint32_t spStatus = *SP_STATUS;
			const bool fromDmem = ((status & DP_STATUS_DMEM_DMA) != 0);
			const std::uint32_t base = (fromDmem ? 0xA4000000u : 0xA0000000u);
			const std::uint32_t mask = (fromDmem ? 0xFF8u : 0xFFFFF8u);
			auto wordAt = [base, mask](std::uint32_t address) {
				return *reinterpret_cast<volatile std::uint64_t*>(std::uintptr_t(base | (address & mask)));
			};

			// The segment is walked from where the RDP was pointed at it up to where it stopped: the state commands
			// are kept at their last occurrence, and the dump begins on a command boundary. The command it hangs on is
			// at or a little before DP_CURRENT, which is how far the RDP has FETCHED.
			enum { OtherModes, Combine, TexImage, ColorImage, Scissor, Tlut, Tile0, Tile1, Tile2, Size0, Size1, Size2, StateCount };
			std::uint64_t state[StateCount] = {};
			bool seen[StateCount] = {};
			constexpr std::uint32_t WordsBefore = 28, DumpRows = 18;
			std::uint32_t dumpStart = (current - WordsBefore * 8) & ~7u;
			std::uint32_t commands = 0;
			if (start <= current && current - start <= 0x40000) {
				bool dumpAligned = false;
				for (std::uint32_t address = start; address < current; commands++) {
					const std::uint64_t word = wordAt(address);
					const std::uint32_t tile = std::uint32_t(word >> 24) & 7;
					std::int32_t slot = -1;
					switch (std::uint32_t(word >> 56) & 0x3F) {
						case 0x2F: slot = OtherModes; break;
						case 0x3C: slot = Combine; break;
						case 0x3D: slot = TexImage; break;
						case 0x3F: slot = ColorImage; break;
						case 0x2D: slot = Scissor; break;
						case 0x30: slot = Tlut; break;
						case 0x35: slot = (tile <= 2 ? std::int32_t(Tile0 + tile) : -1); break;
						case 0x32: case 0x33: case 0x34: slot = (tile <= 2 ? std::int32_t(Size0 + tile) : -1); break;
					}
					if (slot >= 0) {
						state[slot] = word;
						seen[slot] = true;
					}
					if (!dumpAligned && address + WordsBefore * 8 >= current) {
						dumpStart = address;
						dumpAligned = true;
					}
					address += RdpCommandWords(word) * 8;
				}
			}

			const std::uint32_t origin = *VI_ORIGIN & 0xFFFFFF;
			const std::int32_t width = std::int32_t(*VI_WIDTH & 0xFFF);
			const bool wide = ((*VI_CTRL & 3) == 3);
			if (origin != 0 && width > 0) {
				// Drawn straight into the frame the VI is scanning out, through the uncached segment
				surface_t screen = surface_make(reinterpret_cast<void*>(std::uintptr_t(0xA0000000u | origin)),
					wide ? FMT_RGBA32 : FMT_RGBA16, std::uint16_t(width), ScreenHeight, std::uint16_t(width * (wide ? 4 : 2)));
				const std::uint32_t black = graphics_make_color(0, 0, 0, 255);
				graphics_fill_screen(&screen, black);

				// 8x8 characters, kept clear of the edges a CRT overscans
				constexpr std::int32_t MarginX = 16, MarginY = 16;
				std::int32_t row = 0;
				char line[48];
				auto print = [&](char* lineEnd, std::uint32_t color) {
					*lineEnd = '\0';
					graphics_set_color(color, black);
					graphics_draw_text(&screen, MarginX, MarginY + row * 8, line);
					row++;
				};
				const std::uint32_t yellow = graphics_make_color(255, 224, 64, 255);
				const std::uint32_t white = graphics_make_color(255, 255, 255, 255);
				const std::uint32_t grey = graphics_make_color(160, 160, 160, 255);

				char* p = WriteText(line, "RDP HANG f=");
				p = WriteHex(p, RdpDevice::GetSceneCounter(), 6);
				p = WriteText(p, " st="); p = WriteHex(p, status, 4);
				p = WriteText(p, " sp="); p = WriteHex(p, spStatus, 4);
				print(p, yellow);

				p = WriteText(line, "b="); p = WriteHex(p, start, 6);
				p = WriteText(p, " c="); p = WriteHex(p, current, 6);
				p = WriteText(p, " e="); p = WriteHex(p, end, 6);
				p = WriteText(p, " n="); p = WriteHex(p, commands, 4);
				print(p, yellow);

				for (std::int32_t i = 0; i < StateCount; i += 2) {
					p = line;
					for (std::int32_t j = i; j < i + 2; j++) {
						if (j > i) {
							*p++ = ' ';
						}
						p = (seen[j] ? WriteHex(p, state[j], 16) : WriteText(p, "----------------"));
					}
					print(p, grey);
				}

				p = WriteText(line, "d="); p = WriteHex(p, dumpStart, 6);
				print(p, yellow);
				for (std::uint32_t i = 0; i < DumpRows - 1; i++) {
					p = line;
					for (std::uint32_t j = 0; j < 2; j++) {
						const std::uint32_t address = dumpStart + (i * 2 + j) * 8;
						*p++ = (address == (current & ~7u) ? '>' : ' ');
						p = WriteHex(p, wordAt(address), 16);
					}
					print(p, white);
				}
			}

			// Interrupts stay disabled from here on - nothing may run over the report
			while (true) {
			}
		}

		/** @brief VI interrupt handler: reports the RDP once it has been stuck on one command for HangTimeoutMs */
		void RdpHangWatchdog()
		{
			const std::uint32_t status = *DP_STATUS;
			const std::uint32_t current = *DP_CURRENT;
			const std::uint64_t now = get_ticks();
			// FREEZE is only ever set by libdragon's own crash handler, which reports by itself
			if ((status & DP_STATUS_BUSY) == 0 || (status & DP_STATUS_FREEZE) != 0 || current != hangLastCurrent || hangSince == 0) {
				hangLastCurrent = current;
				hangSince = now;
				return;
			}
			if (now - hangSince >= TICKS_FROM_MS(HangTimeoutMs)) {
				ReportRdpHang(status, current);
			}
		}
	}

	// ── Session ──────────────────────────────────────────────────────────────────────────────────

	void RdpDevice::InitializeRdp()
	{
		if (_rdpInitialized) {
			return;
		}

		// The window backend owns the video mode (display_init has already run); this brings up the rdpq
		// command layer on top of it. No Z buffer is ever attached - the game draws 2D in painter's order,
		// so there is nothing for a depth test to arbitrate, and its 150 KB of RDRAM stay available.
		rdpq_init();
		// The part of the dispatch state that doesn't start as zeros (see RDP_DISPATCH_STATE)
		modeBaseDirty = true;
		tmemCurrentSlot = 1;
		tmemNeedsSync = true;
		for (std::int32_t& edge : appliedScissor) {
			edge = -1;
		}
		{
			// See ChooseDispatchStackPlace()
			std::uint8_t busy[DataCacheLineCount] = {};
			MarkDispatchState(busy);
			MarkDataCacheLines(busy, cachedPv, sizeof(cachedPv));
			MarkDataCacheLines(busy, &_currentProgram, sizeof(_currentProgram));
			MarkDataCacheLines(busy, _boundTextures, sizeof(_boundTextures));
			MarkDataCacheLines(busy, _boundUniformRanges, sizeof(_boundUniformRanges));
			MarkDataCacheLines(busy, &_blending, sizeof(_blending));
			MarkDataCacheLines(busy, &_scissor, sizeof(_scissor));
			MarkDataCacheLines(busy, &_viewport, sizeof(_viewport));
			MarkDataCacheLines(busy, &_currentRenderTarget, sizeof(_currentRenderTarget));
			MarkDataCacheLines(busy, &_paletteTexture, sizeof(_paletteTexture));
			MarkDataCacheLines(busy, &_paletteGeneration, sizeof(_paletteGeneration));
			MarkDataCacheLines(busy, &_logicalWidth, sizeof(_logicalWidth));
			MarkDataCacheLines(busy, &_logicalHeight, sizeof(_logicalHeight));
			ChooseDispatchStackPlace(busy);
		}
		// SYNC_LOAD / SYNC_TILE are left AUTOMATIC. They used to be hand-issued around the double-buffered
		// TMEM slots, on the reasoning that alternating slots gives the RDP a primitive of slack before a
		// slot is rewritten (see the TMEM note above UploadWindow). libdragon's own validator disagrees, and
		// it is right: on one boot to the main menu it counted 277,386 "tile N might be busy, SYNC_TILE is
		// missing" and 89,684 "writing to TMEM while busy, SYNC_LOAD missing". One primitive of slack is not
		// a guarantee - the RDP can still be reading the slot being overwritten - and the result is the hang
		// this console showed after the intro, with libdragon's handler reporting a triggered RDP hardware
		// bug and DP_STATUS 0x170 (tmem, pipe and dma busy). A race only bites when the timing lines up,
		// which is why it survived earlier builds. Measured A/B in a level, autosync on vs off: 27.57 vs
		// 27.29 ms/frame, so the syncs cost ~0.28 ms (~1%), all of it in draw. If that ever needs winning
		// back, the answer is fewer uploads, not fewer syncs.
		for (std::int32_t i = 0; i < 2; i++) {
			triFmtTex[i] = TRIFMT_TEX;
			triFmtTex[i].tex_tile = rdpq_tile_t(i);
			triFmtShadeTex[i] = TRIFMT_SHADE_TEX;
			triFmtShadeTex[i].tex_tile = rdpq_tile_t(i);
		}
		// A two-cycle draw samples through the tile AFTER its own as well - the texture unit fetches TEX1 from the
		// next tile in the second cycle, whether the combiner reads it or not - so a two-cycle draw from the second
		// TMEM slot (TILE1) would read through TILE2 too. The dispatch no longer draws in two-cycle mode (see CombGain),
		// but libdragon's own paths still do (the FMV's YUV conversion). Nothing ever programs that tile, and rdpq_init() resets the
		// modes and the images but no tile descriptor: on a console it keeps whatever the RDP powered up with, while
		// every emulator starts it zeroed. So the tiles the dispatch does not own (0 and 1 are the slots, 7 is
		// libdragon's) get a harmless descriptor once: RGBA16 at the bottom of TMEM, one texel, clamped.
		for (std::int32_t tile = 2; tile < 7; tile++) {
			rdpq_set_tile(rdpq_tile_t(tile), FMT_RGBA16, 0, 8, nullptr);
			rdpq_set_tile_size(rdpq_tile_t(tile), 0, 0, 1, 1);
		}
		// See ReportRdpHang()
		register_VI_handler(&RdpHangWatchdog);

		_rdpInitialized = true;
		LOGI("RDP session initialized: {}x{} RGBA16, {} TLUT slots, {} B TMEM windows",
			ScreenWidth, ScreenHeight, MaxTlutSlots, 4096);
	}

	void RdpDevice::ApplyDrawTarget()
	{
		if (rdpAttached && attachedTarget == _currentRenderTarget) {
			return;
		}
		if (rdpAttached) {
			// rdpq_attach nests as a stack; strict detach/attach keeps it one level deep
			rdpq_detach();
			rdpAttached = false;
		}

		if (_currentRenderTarget != nullptr) {
			RdpTexture* texture = _currentRenderTarget->GetColorTexture(0);
			const surface_t* surface = (texture != nullptr ? texture->GetRenderTargetSurface() : nullptr);
			if (surface == nullptr) {
				return;		// No surface to render into; the draws will be skipped by their own checks
			}
			rdpq_attach(surface, nullptr);
		} else {
			if (screenSurface == nullptr) {
				screenSurface = AcquireScreenSurface();
			}
			rdpq_attach(screenSurface, nullptr);
		}
		attachedTarget = _currentRenderTarget;
		drawingToTarget = (attachedTarget != nullptr);
		rdpAttached = true;
		// Attaching re-runs the auto-scissor and nothing else about the pipeline state is worth trusting
		InvalidateAppliedState();
		InvalidateTmemWindow();
		appliedScissor[0] = -1;
	}

	void RdpDevice::ApplyScissor()
	{
		std::int32_t x = 0, y = 0, w = ScreenWidth, h = ScreenHeight;
		std::int32_t targetW = ScreenWidth, targetH = ScreenHeight;
		if (_currentRenderTarget != nullptr) {
			const RdpTexture* texture = _currentRenderTarget->GetColorTexture(0);
			targetW = (texture != nullptr ? texture->GetWidth() : ScreenWidth);
			targetH = (texture != nullptr ? texture->GetHeight() : ScreenHeight);
			w = targetW;
			h = targetH;
		}
		if (_scissor.Enabled) {
			float scaleX, scaleY;
			GetTargetScale(scaleX, scaleY);
			// The engine hands scissor rectangles in top-down logical coordinates (see RhiFwd.h), which map
			// straight onto raster rows of the screen and of a target alike, as both are stored top-down
			x = std::int32_t(float(_scissor.Rect.X) * scaleX);
			y = std::int32_t(float(_scissor.Rect.Y) * scaleY);
			w = std::int32_t(float(_scissor.Rect.W) * scaleX);
			h = std::int32_t(float(_scissor.Rect.H) * scaleY);
			if (x < 0) { w += x; x = 0; }
			if (y < 0) { h += y; y = 0; }
			if (x + w > targetW) { w = targetW - x; }
			if (y + h > targetH) { h = targetH - y; }
			if (w < 0) { w = 0; }
			if (h < 0) { h = 0; }
		}
		if (appliedScissor[0] == x && appliedScissor[1] == y && appliedScissor[2] == w && appliedScissor[3] == h) {
			return;
		}
		rdpq_set_scissor(x, y, x + w, y + h);
		appliedScissor[0] = x;
		appliedScissor[1] = y;
		appliedScissor[2] = w;
		appliedScissor[3] = h;
	}

	void RdpDevice::GetTargetScale(float& scaleX, float& scaleY)
	{
		if (_currentRenderTarget != nullptr) {
			// Render-to-texture passes render 1:1 into the target surface
			scaleX = 1.0f;
			scaleY = 1.0f;
		} else {
			scaleX = (_logicalWidth > 0 ? float(ScreenWidth) / float(_logicalWidth) : 1.0f);
			scaleY = (_logicalHeight > 0 ? float(ScreenHeight) / float(_logicalHeight) : 1.0f);
		}
	}


	void RdpDevice::PresentFrame()
	{
		if (!_rdpInitialized) {
			return;
		}
		if (rdpAttached && attachedTarget != nullptr) {
			// A frame must not end attached to a render target; put the screen back
			rdpq_detach();
			rdpAttached = false;
		}
		if (!rdpAttached) {
			if (screenSurface == nullptr) {
				// Nothing was drawn this frame; still flip a cleared buffer so the display keeps its pacing
				// and a frame that produced no geometry does not show the previous one's contents
				screenSurface = AcquireScreenSurface();
				rdpq_attach(screenSurface, nullptr);
				rdpq_clear(color_from_packed32(PackRgba(QuantizeChannel(_clearColor.R),
					QuantizeChannel(_clearColor.G), QuantizeChannel(_clearColor.B), 255)));
			} else {
				rdpq_attach(screenSurface, nullptr);
			}
			rdpAttached = true;
		}

		if (TraceDrawStatistics && TraceDumpFramebufferAt != 0 && _sceneCounter == TraceDumpFramebufferAt && screenSurface != nullptr) {
			rspq_wait();
			const std::uint8_t* fb = static_cast<const std::uint8_t*>(UncachedAddr(screenSurface->buffer));
			const std::size_t bytes = std::size_t(screenSurface->stride) * screenSurface->height;
			static const char Hex[] = "0123456789abcdef";
			char line[7 + 128 + 1];
			std::memcpy(line, "FBDUMP:", 7);
			::write(STDERR_FILENO, "FBDUMP:BEGIN\n", 13);
			for (std::size_t i = 0; i < bytes; i += 64) {
				const std::size_t n = std::min<std::size_t>(64, bytes - i);
				for (std::size_t j = 0; j < n; j++) {
					line[7 + j * 2] = Hex[fb[i + j] >> 4];
					line[7 + j * 2 + 1] = Hex[fb[i + j] & 15];
				}
				line[7 + n * 2] = '\n';
				::write(STDERR_FILENO, line, 7 + n * 2 + 1);
			}
			::write(STDERR_FILENO, "FBDUMP:END\n", 11);
		}


		// Schedules the display flip behind the RDP's completion and returns immediately, so the CPU
		// builds the next frame while the RDP finishes this one (display_get() at the next frame's first
		// draw is what paces the pipeline). Every RDRAM store the queued commands DMA out of (texel
		// stores, TLUT slots, lightmap surfaces) carries a used-in-frame stamp, and its writer checks the
		// frame's syncpoint below - waiting only when the stamped frame has genuinely not retired yet.
		rdpq_detach_show();
		ReportRdpCounters();
		if (pendingFrameSyncpointCount == MaxPendingFrameSyncpoints) {
			// The RDP has fallen several frames behind (never under the display pacing); retire the oldest
			rspq_syncpoint_wait(pendingFrameSyncpoints[0].Syncpoint);
			RetireFrameSyncpoints(1);
		}
		pendingFrameSyncpoints[pendingFrameSyncpointCount++] = { _sceneCounter, rspq_syncpoint_new() };

		if (TraceDrawStatistics) {
			const std::uint32_t now = std::uint32_t(get_ticks());
			if (traceLastTicks != 0) {
				traceFrameTicks += std::uint32_t(now - traceLastTicks);
				traceFrameCount++;
			}
			traceLastTicks = now;

			if ((_sceneCounter % 30) == 0) {
				const std::uint32_t avgUs = (traceFrameCount > 0
					? std::uint32_t(TICKS_TO_US(traceFrameTicks / traceFrameCount)) : 0);
				const std::uint32_t frames = (traceFrameCount > 0 ? traceFrameCount : 1);
				LOGI("Frame {} split: {} us rect calls, {} us state, {} us tilemesh, sprites {} us setup/{} us loop/{} us fn",
					_sceneCounter, std::uint32_t(TICKS_TO_US(traceRectTicks) / frames), std::uint32_t(TICKS_TO_US(traceStateTicks) / frames),
					std::uint32_t(TICKS_TO_US(traceTileMeshTicks) / frames),
					std::uint32_t(TICKS_TO_US(traceSpriteSetupTicks) / frames), std::uint32_t(TICKS_TO_US(traceSpriteLoopTicks) / frames), std::uint32_t(TICKS_TO_US(traceSpriteFnTicks) / frames));
				traceRectTicks = 0; traceStateTicks = 0; traceTileMeshTicks = 0;
				traceSpriteSetupTicks = 0; traceSpriteLoopTicks = 0; traceSpriteFnTicks = 0;
				LOGI("Frame {} ({} us/frame; {} us dispatch, {} us tmem, {} us displaywait): {} draws/{} inst, {} rects ({} blits, {} banded) + {} tris in {} strips, TMEM {} up/{} hit/{} KB, TLUT {} up/{} conv/{} wait, {} comb/{} prim, {} refresh/{} bake/{} KB wb",
					_sceneCounter, avgUs,
					std::uint32_t(TICKS_TO_US(traceDispatchTicks) / (traceFrameCount > 0 ? traceFrameCount : 1)),
					std::uint32_t(TICKS_TO_US(traceUploadTicks) / (traceFrameCount > 0 ? traceFrameCount : 1)),
					std::uint32_t(TICKS_TO_US(traceDisplayTicks) / (traceFrameCount > 0 ? traceFrameCount : 1)),
					stats.Dispatches, stats.Instances, stats.Rects, stats.Blits, stats.Banded, stats.Triangles, stats.Strips,
					stats.WindowUploads, stats.WindowHits, stats.WindowBytes / 1024, stats.TlutUploads,
					stats.TlutConversions, stats.TlutEvictWaits, stats.ModeChanges, stats.PrimChanges,
					stats.StoreRefreshes, stats.BakeRebuilds, stats.StoreWritebackBytes / 1024);
				traceFrameTicks = 0;
				traceFrameCount = 0;
				traceDispatchTicks = 0;
				traceUploadTicks = 0;
				traceDisplayTicks = 0;
			}
			stats = FrameStats();
		}

		rdpAttached = false;
		attachedTarget = nullptr;
		drawingToTarget = false;
		screenSurface = nullptr;
		InvalidateAppliedState();
		InvalidateTmemWindow();
		appliedScissor[0] = -1;
		_sceneCounter++;
	}

	void RdpDevice::ResizeScreenFramebuffer(std::int32_t width, std::int32_t height)
	{
		if (width > 0 && height > 0) {
			_logicalWidth = width;
			_logicalHeight = height;
		}
	}

	void RdpDevice::BeginWindowPass(std::int32_t width, std::int32_t height)
	{
		_sceneWidth = _logicalWidth;
		_sceneHeight = _logicalHeight;
		ResizeScreenFramebuffer(width, height);
	}

	void RdpDevice::EndWindowPass()
	{
		ResizeScreenFramebuffer(_sceneWidth, _sceneHeight);
	}

	// ── State ────────────────────────────────────────────────────────────────────────────────────

	void RdpDevice::SetBlendingEnabled(bool enabled) { _blending.Enabled = enabled; }
	void RdpDevice::SetBlendingFactors(nCine::BlendingFactor srcRgb, nCine::BlendingFactor dstRgb, nCine::BlendingFactor srcAlpha, nCine::BlendingFactor dstAlpha)
	{
		_blending.SrcRgb = srcRgb;
		_blending.DstRgb = dstRgb;
		_blending.SrcAlpha = srcAlpha;
		_blending.DstAlpha = dstAlpha;
	}
	RdpDevice::BlendingState RdpDevice::GetBlendingState() { return _blending; }
	void RdpDevice::SetBlendingState(const BlendingState& state) { _blending = state; }

	void RdpDevice::SetDepthTestEnabled(bool enabled) { _depthTest.TestEnabled = enabled; }
	void RdpDevice::SetDepthMaskEnabled(bool enabled) { _depthTest.MaskEnabled = enabled; }
	RdpDevice::DepthTestState RdpDevice::GetDepthTestState() { return _depthTest; }
	void RdpDevice::SetDepthTestState(const DepthTestState& state) { _depthTest = state; }

	void RdpDevice::SetCullFaceEnabled(bool enabled) { _cullFace.Enabled = enabled; }
	RdpDevice::CullFaceState RdpDevice::GetCullFaceState() { return _cullFace; }
	void RdpDevice::SetCullFaceState(const CullFaceState& state) { _cullFace = state; }

	RdpDevice::ScissorState RdpDevice::GetScissorState() { return _scissor; }
	void RdpDevice::SetScissorState(const ScissorState& state) { _scissor = state; }
	void RdpDevice::SetScissor(const Recti& rect)
	{
		// Same contract as the GL device: setting a rect also enables the test (callers like RenderCommand
		// and Viewport rely on it and restore via SetScissorState afterwards)
		_scissor.Enabled = true;
		_scissor.Rect = rect;
	}
	void RdpDevice::SetScissorTestEnabled(bool enabled) { _scissor.Enabled = enabled; }

	Recti RdpDevice::GetViewport() { return _viewport; }
	void RdpDevice::SetViewport(const Recti& rect) { _viewport = rect; }
	void RdpDevice::InitViewport(std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height)
	{
		_viewport = Recti(x, y, width, height);
	}

	Colorf RdpDevice::GetClearColor() { return _clearColor; }
	void RdpDevice::SetClearColor(const Colorf& color) { _clearColor = color; }

	void RdpDevice::Clear(ClearFlags flags)
	{
		if (!_rdpInitialized) {
			return;
		}
		ApplyDrawTarget();
		if (!rdpAttached) {
			return;
		}
		// The clear is bounded by the scissor, exactly like glClear is by the scissor test (the RDP's
		// fill rectangle is scissored like every other primitive)
		ApplyScissor();
		if ((flags & ClearFlags::Color) == ClearFlags::Color) {
			rdpq_clear(color_from_packed32(PackRgba(QuantizeChannel(_clearColor.R),
				QuantizeChannel(_clearColor.G), QuantizeChannel(_clearColor.B), QuantizeChannel(_clearColor.A))));
			// rdpq_clear pushes/pops the mode stack around its fill, but the defensive invalidation is
			// cheap and keeps this path independent of that implementation detail
			InvalidateAppliedState();
		}
		// No depth or stencil buffer is ever attached on this backend
	}

	// ── Draw Entry Points ────────────────────────────────────────────────────────────────────────

	void RdpDevice::DrawArrays(PrimitiveType primitive, std::int32_t firstVertex, std::int32_t numVertices)
	{
		Dispatch(primitive, firstVertex, numVertices);
	}
	void RdpDevice::DrawArraysInstanced(PrimitiveType primitive, std::int32_t firstVertex, std::int32_t numVertices, std::int32_t numInstances)
	{
		static_cast<void>(numInstances);
		Dispatch(primitive, firstVertex, numVertices);
	}
	const std::uint16_t* RdpDevice::ResolveHostIndices(IndexFormat indexFormat, std::uintptr_t indexOffset, std::uint32_t numIndices)
	{
		// Only the mesh dispatches read the vertex stream, and only through the 16-bit indices the pipeline
		// produces (Geometry hands out no other width). Anything else falls back to the non-indexed walk,
		// which is also what a draw with no index buffer bound gets.
		if (indexFormat != IndexFormat::UInt16 || numIndices == 0 || _currentProgram == nullptr) {
			return nullptr;
		}
		const RdpBuffer* ibo = _currentProgram->GetBoundIbo();
		if (ibo == nullptr || indexOffset + numIndices * sizeof(std::uint16_t) > ibo->GetSize()) {
			return nullptr;
		}
		return reinterpret_cast<const std::uint16_t*>(ibo->HostData() + indexOffset);
	}

	void RdpDevice::DrawElements(PrimitiveType primitive, std::uint32_t numIndices, IndexFormat indexFormat, std::uintptr_t indexOffset, std::int32_t baseVertex)
	{
		// The index count doubles as the vertex count, unchanged: the procedural quad family never reads the
		// stream and derives its instance count from it, so only the mesh dispatches take the range as well.
		Dispatch(primitive, baseVertex, std::int32_t(numIndices),
			ResolveHostIndices(indexFormat, indexOffset, numIndices), std::int32_t(numIndices));
	}
	void RdpDevice::DrawElementsInstanced(PrimitiveType primitive, std::uint32_t numIndices, IndexFormat indexFormat, std::uintptr_t indexOffset, std::int32_t numInstances, std::int32_t baseVertex)
	{
		static_cast<void>(numInstances);
		Dispatch(primitive, baseVertex, std::int32_t(numIndices),
			ResolveHostIndices(indexFormat, indexOffset, numIndices), std::int32_t(numIndices));
	}

	FenceHandle RdpDevice::InsertFence()
	{
		return reinterpret_cast<FenceHandle>(std::uintptr_t(1));
	}
	void RdpDevice::DeleteFence(FenceHandle& fence)
	{
		fence = nullptr;
	}
	bool RdpDevice::ClientWaitFence(FenceHandle fence, std::uint64_t timeoutNs)
	{
		static_cast<void>(fence);
		static_cast<void>(timeoutNs);
		return true;
	}

	void RdpDevice::SetupInitialState()
	{
		_blending = BlendingState();
		_depthTest = DepthTestState();
		_cullFace = CullFaceState();
		_scissor = ScissorState();
	}

	// ── Extensions ───────────────────────────────────────────────────────────────────────────────

	void RdpDevice::BindProgram(RdpShaderProgram* program) { _currentProgram = program; }
	RdpShaderProgram* RdpDevice::CurrentProgram() { return _currentProgram; }

	void RdpDevice::BindTexture(std::uint32_t unit, const RdpTexture* texture)
	{
		if (unit < MaxTextureUnits) {
			_boundTextures[unit] = texture;
		}
	}

	void RdpDevice::UnbindTexture(const RdpTexture* texture)
	{
		for (std::uint32_t i = 0; i < MaxTextureUnits; i++) {
			if (_boundTextures[i] == texture) {
				_boundTextures[i] = nullptr;
			}
		}
		if (_paletteTexture == texture) {
			_paletteTexture = nullptr;
		}
		// A destroyed texture's store must not stay referenced by a resident TMEM window or a TLUT slot.
		// Anything already submitted is safe: resources are only ever destroyed between frames (level
		// loads, menu transitions), and PresentFrame() has drained the queue by then.
		InvalidateTmemWindow();
		for (std::int32_t i = 0; i < MaxTlutSlots; i++) {
			if (tlutSlots[i].Palette == texture) {
				tlutSlots[i].Valid = false;
				tlutSlots[i].Palette = nullptr;
			}
		}
	}

	const RdpTexture* RdpDevice::GetBoundTexture(std::uint32_t unit)
	{
		return (unit < MaxTextureUnits ? _boundTextures[unit] : nullptr);
	}

	void RdpDevice::BindUniformRange(std::uint32_t index, const std::uint8_t* data, std::uint32_t size)
	{
		if (index < MaxUniformBindings) {
			_boundUniformRanges[index].Data = data;
			_boundUniformRanges[index].Size = size;
		}
	}

	void RdpDevice::SetRenderTarget(RdpRenderTarget* renderTarget)
	{
		// The draw path reacts lazily at the next draw or clear (ApplyDrawTarget)
		_currentRenderTarget = renderTarget;
	}

	void RdpDevice::UnbindRenderTarget(const RdpRenderTarget* renderTarget)
	{
		if (_currentRenderTarget == renderTarget) {
			_currentRenderTarget = nullptr;
		}
		if (attachedTarget == renderTarget && rdpAttached) {
			rdpq_detach();
			rdpAttached = false;
			attachedTarget = nullptr;
			drawingToTarget = false;
		}
	}

	// ── Palette TLUTs ────────────────────────────────────────────────────────────────────────────

	void RdpDevice::RegisterPaletteTexture(RdpTexture* texture)
	{
		_paletteTexture = texture;
		NotifyPaletteTextureChanged(texture, 0, texture != nullptr ? texture->GetHeight() : 0);
	}

	void RdpDevice::NotifyPaletteTextureChanged(RdpTexture* texture, std::int32_t firstRow, std::int32_t rowCount)
	{
		if (texture != _paletteTexture) {
			return;
		}
		_paletteGeneration++;
		for (std::int32_t i = 0; i < MaxTlutSlots; i++) {
			if (tlutSlots[i].Palette == texture && tlutSlots[i].Offset >= (firstRow - 1) * 256 &&
				tlutSlots[i].Offset < (firstRow + rowCount) * 256) {
				tlutSlots[i].Valid = false;
				tlutSlots[i].Palette = nullptr;
			}
		}
	}

	// ── Lighting Hook ────────────────────────────────────────────────────────────────────────────

	namespace
	{
		// The lightmap combine texture, IA16 with the multiply factor encoded in ALPHA (see below). Four
		// buffers cycled per combine: splitscreen runs the hook twice per frame and presentation keeps a
		// frame of commands in flight, so a buffer has to survive two frames' worth of combines before it
		// is rewritten. The stamp guard below catches anything beyond that (three-way splitscreen).
		struct LightmapSurface
		{
			std::uint8_t* Data = nullptr;
			std::size_t Size = 0;
			std::uint32_t LastUsedFrame = 0;
			bool Used = false;
		};
		LightmapSurface lightmapSurfaces[4];
		std::int32_t nextLightmapSurface = 0;
		// Every rebuilt lightmap is new content; a fresh stamp defeats the TMEM window dedup
		std::uint32_t lightmapVersion = 0;
	}

	void RdpDevice::SetPendingSoftwareLighting(const std::uint64_t* lightmap, std::int32_t lmW, std::int32_t lmH, std::int32_t scale,
		std::int32_t vpX, std::int32_t vpY, std::int32_t vpW, std::int32_t vpH, float ambR, float ambG, float ambB,
		bool waterActive, float waterLevelPx, float waterTime, float waterCamY)
	{
		// The lightmap scale and the water parameters are part of the cross-backend interface but have no
		// consumer here - the lightmap pass stretches the whole map over the viewport whatever its scale,
		// and the water is a fixed_function block of the CombineWithWater programs now, which reads the
		// waterline and the ambient colour off the draw's own uniforms (see CombineWithWater.shader). Only
		// the software backend, whose richer per-row water is its own, still reads them.
		static_cast<void>(scale);
		static_cast<void>(waterActive);
		static_cast<void>(waterLevelPx);
		static_cast<void>(waterTime);
		static_cast<void>(waterCamY);

		PendingSoftwareLight light;
		light.LmW = lmW;
		light.LmH = lmH;
		light.VpX = vpX;
		light.VpY = vpY;
		light.VpW = vpW;
		light.VpH = vpH;

		if (lightmap != nullptr && lmW > 0 && lmH > 0) {
			// The other consoles draw the CPU lightmap with a dst * src multiply blend; the RDP's blender
			// cannot multiply memory by a texel at all (its B mux only takes 1-A / coverage / one / zero),
			// so the multiply is ENCODED IN ALPHA instead: an IA16 texture whose alpha is 1-f, drawn with
			// combiner RGB 0 under alpha-over blending, computes mem*(1-a) = mem*f per pixel. The factor
			// f = r*(1+g) + amb*(1-r) is the multiply-only approximation shared with the GX/PVR/GU
			// backends, collapsed to the AMBIENT LUMINANCE - a per-channel ambient tint cannot ride a
			// single alpha (TODO: an additive second pass could restore the hue if it ever shows).
			const std::uint32_t amb = std::min(std::uint32_t(AmbientLuminance(ambR, ambG, ambB) * 4096.0f + 0.5f), std::uint32_t(4096));
			light.Stride = ((lmW * 2) + 7) & ~7;
			const std::size_t size = std::size_t(light.Stride) * std::size_t(lmH);
			LightmapSurface& lm = lightmapSurfaces[nextLightmapSurface];
			nextLightmapSurface = (nextLightmapSurface + 1) % 4;
			if (lm.Used && !IsFrameRetired(lm.LastUsedFrame)) {
				// The buffer's previous contents may still be DMAed by the in-flight frame; wait for it.
				// Unreachable with up to two combines per frame (the buffer count covers those).
				WaitForFrame(lm.LastUsedFrame);
			}
			if (lm.Data == nullptr || lm.Size < size) {
				if (lm.Data != nullptr) {
					free(lm.Data);
				}
				lm.Data = static_cast<std::uint8_t*>(memalign(64, size));
				lm.Size = (lm.Data != nullptr ? size : 0);
			}
			lm.LastUsedFrame = _sceneCounter;
			lm.Used = true;
			if (lm.Data != nullptr) {
				// Unlit runs repeat the same texel across long spans, so remembering the last converted one
				// turns most of the surface into a compare and a store. No texel can have all bits set.
				std::uint64_t lastTexel = ~std::uint64_t(0);
				std::uint16_t lastResult = 0;
				// Rows are flipped at build time - the lightmap's row 0 corresponds to the bottom of the
				// displayed viewport (the convention the CPU lightmap is built in) - so the rectangle samples T ascending
				for (std::int32_t y = 0; y < lmH; y++) {
					const std::uint64_t* DEATH_RESTRICT src = lightmap + std::size_t(lmH - 1 - y) * lmW;
					std::uint16_t* DEATH_RESTRICT dst = reinterpret_cast<std::uint16_t*>(lm.Data + std::size_t(y) * light.Stride);
					for (std::int32_t x = 0; x < lmW; x++) {
						const std::uint64_t texel = src[x];
						if (texel != lastTexel) {
							lastTexel = texel;
							// Both channels are clamped to 1, with 12 fractional bits, which makes 24 of the factor
							const std::uint32_t r = std::min(std::uint32_t(texel >> 32) >> 12, std::uint32_t(4096));
							const std::uint32_t g = std::min(std::uint32_t(texel) >> 12, std::uint32_t(4096));
							const std::uint32_t f = amb * 4096 + r * (4096 + g - amb);
							// IA16: intensity byte unused (RGB comes out of the combiner as 0), alpha = 1-f
							lastResult = std::uint16_t(f < (1 << 24) ? 255 - (((f >> 4) * 255 + (1 << 19)) >> 20) : 0);
						}
						dst[x] = lastResult;
					}
				}
				data_cache_hit_writeback(lm.Data, size);
				light.Texels = lm.Data;
			}
		}

		_pendingSoftwareLights.push_back(light);
	}

	void RdpDevice::EndFrame()
	{
		if (!_pendingSoftwareLights.empty()) {
			static bool warnedLeftoverLights = false;
			if (!warnedLeftoverLights) {
				warnedLeftoverLights = true;
				LOGW("Dropping {} unconsumed software-lighting entries", _pendingSoftwareLights.size());
			}
			_pendingSoftwareLights.clear();
		}
	}

	void RdpDevice::ApplyPendingSoftwareLighting()
	{
		if (_pendingSoftwareLights.empty()) {
			return;
		}
		const PendingSoftwareLight light = _pendingSoftwareLights.front();
		_pendingSoftwareLights.erase(_pendingSoftwareLights.begin());

		// Only the lightmap composite: the water overlay is a fixed_function block of the
		// CombineWithWater shaders, run by Dispatch after this hook (see CombineWithWater.shader)
		if (light.Texels == nullptr) {
			return;
		}

		ApplyDrawTarget();
		if (!rdpAttached) {
			return;
		}
		ApplyScissor();

		float scaleX, scaleY;
		GetTargetScale(scaleX, scaleY);
		const float vpX = float(light.VpX) * scaleX, vpY = float(light.VpY) * scaleY;
		const float vpW = float(light.VpW) * scaleX, vpH = float(light.VpH) * scaleY;

		const surface_t lmSurface = surface_make(light.Texels, FMT_IA16,
			std::uint16_t(light.LmW), std::uint16_t(light.LmH), std::uint16_t(light.Stride));
		DrawState state;
		state.Texture = &lmSurface;
		state.TextureVersion = ++lightmapVersion;
		state.Combiner = CombLightmap;
		state.BlendEnabled = true;
		state.Blender = BlendAlphaOver;
		state.Filter = FILTER_BILINEAR;
		SubmitTexturedRect(state, vpX, vpY, vpX + vpW, vpY + vpH,
			0.0f, 0.0f, float(light.LmW), float(light.LmH));
		InvalidateTmemWindow();		// The window key points at a stack surface
	}

	// ── Draw Dispatch ────────────────────────────────────────────────────────────────────────────

	namespace
	{
		/**
			@brief Resolves the texture half of one draw's state: the surface, its TLUT or bake, the filter

			@p paletteOffset is the flat entry index an effect that remaps selected (0 otherwise). Returns
			`false` when there is nothing to sample. Texture coordinates on this backend are texel indices
			of the surface, so the returned scale is simply the source size.
		*/
		bool ResolveTextureState(DrawState& state, RdpTexture* texture, const RdpTexture* paletteTex,
			std::int32_t paletteOffset, std::uint32_t paletteVersion, float& uvScaleU, float& uvScaleV)
		{
			if (texture->NeedsPaletteBake()) {
				// Index + per-pixel alpha has no paletted form: a CPU bake through the palette row is
				// what the other consoles do too. The offset is validated the same way AcquireTlutForRow
				// validates its own - the bake reads 256 entries starting there, and the offset comes in
				// from instance data, so an out-of-range one must not walk past the palette's pixels.
				if (paletteTex == nullptr || paletteTex->GetPixels() == nullptr ||
					paletteOffset < 0 || paletteOffset > paletteTex->GetWidth() * paletteTex->GetHeight() - 256) {
					return false;
				}
				const std::uint32_t* entries = reinterpret_cast<const std::uint32_t*>(paletteTex->GetPixels()) + paletteOffset;
				if (!texture->EnsureBakedStore(entries, std::uint32_t(paletteOffset), paletteVersion, paletteTex)) {
					return false;
				}
			} else if (texture->IsIndexed()) {
				// An 8bpp store can only be read through a TLUT, whatever it is being drawn with - the
				// lookup belongs to the texture read rather than to the effect. An effect that remaps
				// takes the row from the instance; anything else (the fonts) uses the base row.
				const TlutSlot* slot = AcquireTlutForRow(paletteTex, paletteOffset, paletteVersion);
				if (slot == nullptr) {
					return false;
				}
				state.Tlut = slot->GetEntries();
				state.TlutStamp = slot->WriteStamp;
			}
			const surface_t* surface = texture->AcquireSurface();
			if (surface == nullptr) {
				return false;
			}
			state.Texture = surface;
			state.TextureVersion = texture->GetSurfaceStamp();
			state.Filter = (texture->GetMagFilter() == nCine::SamplerFilter::Linear ? FILTER_BILINEAR : FILTER_POINT);
			// GL_REPEAT, for a texture the whole of which fits TMEM: the tile descriptor masks both
			// coordinates and the primitive may address as many periods as its 10.5 coordinates reach
			// (+-1024 texels). A repeating texture too big to be resident keeps the clamped window - the
			// legacy menu's 128x128 tile is drawn once per period for that reason.
			state.RepeatMaskS = 0;
			state.RepeatMaskT = 0;
			if (texture->GetWrapS() == nCine::SamplerWrapping::Repeat && !texture->IsRenderTarget()) {
				const std::uint8_t maskS = WrapMask(surface->width), maskT = WrapMask(surface->height);
				if (maskS != 0 && maskT != 0 && WindowFits(surface, 0, 0, surface->width, surface->height)) {
					state.RepeatMaskS = maskS;
					state.RepeatMaskT = maskT;
				}
			}
			uvScaleU = float(texture->GetWidth());
			uvScaleV = float(texture->GetHeight());
			return true;
		}
	}

	const std::uint8_t* RdpDevice::ResolveInstanceBlockData(std::int32_t& binding)
	{
		// The block itself was resolved once at introspection (see DispatchFacts); only its binding is
		// read per draw, because the material assigns bindings after linking
		const RdpUniformBlock* block = _currentProgram->GetDispatchFacts().InstanceBlock;
		if (block == nullptr) {
			return nullptr;
		}
		binding = block->GetBindingIndex();
		if (binding < 0 || std::uint32_t(binding) >= MaxUniformBindings) {
			binding = 0;
		}
		return _boundUniformRanges[binding].Data;
	}

	const float* RdpDevice::ResolveVertices(std::int32_t firstVertex, std::size_t numVertices, std::size_t floatsPerVertex)
	{
		std::size_t firstFloat = std::size_t(firstVertex) * floatsPerVertex;
		if (_hostVertices != nullptr) {
			return _hostVertices + firstFloat;
		}

		const RdpBuffer* vbo = _currentProgram->GetBoundVbo();
		if (vbo == nullptr) {
			return nullptr;
		}
		firstFloat += std::size_t(_currentProgram->GetBoundVboOffset()) / sizeof(float);
		if ((firstFloat + numVertices * floatsPerVertex) * sizeof(float) > vbo->GetSize()) {
			return nullptr;
		}
		return reinterpret_cast<const float*>(vbo->HostData()) + firstFloat;
	}

	const float* RdpDevice::ResolveProjView()
	{
		if (!_currentProgram->GetDispatchFacts().UsesCamera) {
			return IdentityMatrix;
		}

		// The matrices change once per viewport drawn, while a frame runs a few hundred dispatches
		const std::uint32_t version = RenderResources::GetCameraUniformsVersion();
		if (cachedPvVersion != version) {
			const float* matrices = reinterpret_cast<const float*>(RenderResources::GetCameraUniformsBuffer());
			Mat4Mul(matrices, matrices + 16, cachedPv);
			cachedPvVersion = version;
		}
		return cachedPv;
	}

	void RdpDevice::ComputeRasterFold(Recti& viewport, float& rasterScaleX, float& rasterBiasX,
		float& rasterScaleY, float& rasterBiasY, float* maxScale)
	{
		viewport = (_viewport.W > 0 && _viewport.H > 0)
			? _viewport : Recti(0, 0, _logicalWidth, _logicalHeight);
		float scaleX, scaleY;
		GetTargetScale(scaleX, scaleY);

		// Every pass is top-down (see RhiFwd.h): NDC's y = +1 is raster row 0 of the screen and of a render
		// target alike, as the RDP scans out its buffer top-down and a target is sampled from its first row -
		// which is just the negative sign of the raster Y scale.
		rasterScaleX = 0.5f * float(viewport.W) * scaleX;
		rasterBiasX = rasterScaleX + float(viewport.X) * scaleX;
		rasterScaleY = -0.5f * float(viewport.H) * scaleY;
		rasterBiasY = 0.5f * float(viewport.H) * scaleY + float(viewport.Y) * scaleY;
		if (maxScale != nullptr) {
			*maxScale = std::max(scaleX, scaleY);
		}
	}

	void RdpDevice::DispatchTileMesh(PrimitiveType primitive, std::int32_t firstVertex, std::int32_t numVertices,
		const std::uint16_t* indices, std::int32_t indexCount)
	{
		// A tile-layer mesh is a triangle list of 8-float vertices (position.xy, texcoords.uv, color.rgba) - the
		// layout TileMap::AppendTileQuad() writes and TileMapVs.inc declares, a hard contract of this shader family
		// exactly like the std140 instance block is of the sprite one - or, drawn as points, one packed record per
		// tile, which is what the tile map's grouped emission and its layer cache write for this backend (see
		// TileRecord). A chunk with a single tile in view is a single record: nothing below may take a count that
		// small for a degenerate mesh (a guard that did lost that one tile, the same few wall tiles missing in the
		// same places of a level).
		constexpr std::int32_t FloatsPerVertex = 8;
		constexpr std::int32_t FloatsPerRecord = std::int32_t(sizeof(TileRecord) / sizeof(float));
		const bool packedTiles = (primitive == PrimitiveType::Points);
		if (packedTiles ? (numVertices < 1 || indices != nullptr) : (primitive != PrimitiveType::Triangles || numVertices < 3)) {
			return;
		}
		const std::uint32_t tileMeshStart = (TraceDrawStatistics ? std::uint32_t(get_ticks()) : 0);
		struct TileMeshTimer {
			std::uint32_t Start;
			~TileMeshTimer() { if (TraceDrawStatistics) { traceTileMeshTicks += std::uint32_t(get_ticks()) - Start; } }
		} tileMeshTimer{tileMeshStart};

		// The mesh arrives either as a plain triangle list, or - on the pipeline's indexed path - as the four
		// distinct corners of each quad addressed through the index pattern every quad mesh shares (see
		// RenderResources::GetQuadIndices()). `numVertices` counts element slots either way, three to a
		// triangle; all that differs is how a slot resolves to a vertex, which is what vertexAt() below does.
		// The slots the six-vertex form duplicates become repeated indices, so the two that the quad test
		// further down compares land on the very same vertex in both forms and the test needs no special case.
		//
		// Six indices describe four corners, so the element count is no bound on how far into the stream they
		// reach - and using it as one would reject any mesh whose chunk lands in the last third of the buffer.
		// One integer pass gives the real extent, and checks that the indices address vertices this buffer
		// holds at all.
		std::size_t vertexExtent = std::size_t(numVertices);
		if (indices != nullptr) {
			std::uint32_t maxIndex = 0;
			for (std::int32_t i = 0; i < indexCount; i++) {
				if (indices[i] > maxIndex) {
					maxIndex = indices[i];
				}
			}
			vertexExtent = std::size_t(maxIndex) + 1;
		}
		const float* DEATH_RESTRICT vertices = ResolveVertices(firstVertex, vertexExtent,
			std::size_t(packedTiles ? FloatsPerRecord : FloatsPerVertex));
		if (vertices == nullptr) {
			return;
		}
		// Where an element slot's vertex is: at the slot's own position in the stream, or where its index says
		const auto vertexAt = [vertices, indices](std::int32_t element) {
			return vertices + std::size_t(indices != nullptr ? indices[element] : element) * FloatsPerVertex;
		};

		std::int32_t binding = 0;
		const std::uint8_t* blockData = ResolveInstanceBlockData(binding);
		if (blockData == nullptr) {
			return;
		}

		RdpTexture* texture = const_cast<RdpTexture*>(_boundTextures[0]);
		if (texture == nullptr) {
			return;
		}

		const float* pv = ResolveProjView();
		Transform2D mvp;
		Mat4MulTransform2D(pv, reinterpret_cast<const float*>(blockData + kModelMatrixOffset), mvp);

		// The layer tint modulates every vertex colour, which already carries the per-tile alpha
		float layerColor[4];
		std::memcpy(layerColor, blockData + kColorOffset, sizeof(layerColor));

		// The palette to remap with is whatever the material bound to the palette sampler; the registered
		// global palette is the fallback (mirrors the sprite path). TileMapMeshPalette binds
		// uTexturePalette in its reflection, which is exactly what UsesPalette() reports.
		const bool isPaletteRemap = _currentProgram->UsesPalette();
		const RdpTexture* paletteTex = nullptr;
		if (isPaletteRemap || texture->IsIndexed() || texture->NeedsPaletteBake()) {
			paletteTex = _boundTextures[1];
			if (paletteTex == nullptr || paletteTex == texture) {
				paletteTex = _paletteTexture;
			}
		}

		// Unlike a sprite batch, the whole mesh shares one texture and one palette offset, so the
		// residency, the TLUT and the RDP state are resolved once for the entire layer
		std::int32_t paletteOffset = 0;
		if (isPaletteRemap) {
			float palOffset = 0.0f;
			std::memcpy(&palOffset, blockData + kPaletteOffsetOffset, sizeof(palOffset));
			paletteOffset = std::int32_t(palOffset + 0.5f);
		}
		const std::uint32_t paletteVersion = (paletteTex == _paletteTexture
			? _paletteGeneration : (paletteTex != nullptr ? paletteTex->GetContentVersion() : 0));

		DrawState state;
		float uvScaleU = 1.0f, uvScaleV = 1.0f;
		if (!ResolveTextureState(state, texture, paletteTex, paletteOffset, paletteVersion, uvScaleU, uvScaleV)) {
			return;
		}
		MapBlendRdp(_blending.Enabled, _blending.SrcRgb, _blending.DstRgb, state);
		state.Combiner = CombModulate;

		ApplyDrawTarget();
		if (!rdpAttached) {
			return;
		}
		ApplyScissor();

		// The NDC-to-raster mapping is affine and constant for the whole mesh, so it is folded into the
		// transform once instead of being reapplied per vertex (see ComputeRasterFold)
		Recti viewport;
		float rasterScaleX, rasterBiasX, rasterScaleY, rasterBiasY;
		ComputeRasterFold(viewport, rasterScaleX, rasterBiasX, rasterScaleY, rasterBiasY);
		const Transform2D raster = {
			mvp.Xx * rasterScaleX, mvp.Xy * rasterScaleY,
			mvp.Yx * rasterScaleX, mvp.Yy * rasterScaleY,
			mvp.Tx * rasterScaleX + rasterBiasX, mvp.Ty * rasterScaleY + rasterBiasY
		};

		auto project = [&](const float* v, float& outX, float& outY, float& outU, float& outV) {
			outX = raster.Xx * v[0] + raster.Yx * v[1] + raster.Tx;
			outY = raster.Xy * v[0] + raster.Yy * v[1] + raster.Ty;
			outU = v[2] * uvScaleU;
			outV = v[3] * uvScaleV;
		};

		if (packedTiles) {
			// Only ever produced for an upright view
			if (raster.Xy != 0.0f || raster.Yx != 0.0f || state.Texture == nullptr) {
				return;
			}
			// The particles come as records too, of their own kind (see QuadRecord)
			if ((reinterpret_cast<const TileRecord*>(vertices)->Flags & QuadRecord::IsQuad) != 0) {
				DispatchQuadRecords(state, vertices, numVertices, raster, layerColor);
				return;
			}
			// A tile layer is point-sampled as well (see TileRecord)
			if (state.Filter != FILTER_POINT) {
				return;
			}
			DispatchTileRecords(state, vertices, numVertices, raster, layerColor);
			return;
		}

		const std::int32_t triangleCount = numVertices / 3;
		std::int32_t triangle = 0;
		// Virtually every tile of a layer carries the same colour (white at the layer's alpha), so the
		// four clamp+float-to-int quantizations run once per change instead of once per tile. The colour
		// rides the PRIM register - a tile rectangle carries no shade - and changing it is one command.
		float lastColor[4] = { -1.0f, -1.0f, -1.0f, -1.0f };

		/*
			The fast path for the indexed quads of a tile-layer mesh - the layer's particles (the debris of a
			destroyed tile) and any tile quad a producer writes that way; the layer's own tiles arrive as packed
			records instead (see DispatchTileRecords). Every quad is the four corners AppendTileQuad or
			AppendDebrisQuad wrote - (x, y), (xr, y), (xr, yr), (x, yr) - so an upright one is fully described by
			corners 0 and 2, and a turned one is told apart by the test in the loop and drawn as a triangle pair.
			As long as the raster transform is a scale+translation (no rotation or skew) the screen rectangle
			is two multiply-adds per axis; a point-sampled quad's texel window is the integer texel box its
			corners name (no bilinear guard); and the whole mesh draws with one RDP state, re-applied only
			when the primitive colour changes. Everything the general path below does per quad on top of
			that - the six index/vertex fetches, the quad detection, the four libm floor/ceil calls, the
			window-fit arithmetic and the ten-way state compare - was ~29 us per quad on this CPU.

			The rectangle goes out with the same fixed-point encoding rdpq_texture_rectangle_scaled would
			produce (10.2 screen coordinates, 10.5 texel coordinates, dsdx/dtdy in 5.10), including its
			corrections for an edge past the top-left of the screen - the RDP fields are unsigned.
		*/
		// The indexed form - the particles of the layer (see TileMap::AppendDebrisQuad); a layer's own tiles come
		// as packed records (see above)
		const bool leanTiles = (indices != nullptr && raster.Xy == 0.0f && raster.Yx == 0.0f &&
			state.Filter == FILTER_POINT && state.Texture != nullptr);
		if (leanTiles) {
			ApplyDrawState(state);
			const std::int32_t quadCount = triangleCount / 2;
			const std::int32_t surfW = state.Texture->width, surfH = state.Texture->height;
			// The last spans the texel steps were divided out for (see the rectangle below)
			std::int32_t lastSpanS = 0, lastSpanX = 0, lastSpanT = 0, lastSpanY = 0, lastDsdx = 0, lastDtdy = 0;
			for (std::int32_t quad = 0; quad < quadCount; quad++) {
				const float* c0;
				const float* c2;
				const float* c1 = nullptr;
				const float* c3 = nullptr;
				{
					const std::int32_t element = quad * 6;
					c0 = vertices + std::size_t(indices[element]) * FloatsPerVertex;
					c2 = vertices + std::size_t(indices[element + 2]) * FloatsPerVertex;
					// The particles come in this form too, with their spin folded into the four corners (see
					// TileMap::AppendDebrisQuad). Rebuilt from two OPPOSITE corners, a turned quad collapses onto
					// its bounding box, which stays upright while its width and height pump as the diagonal
					// sweeps round - a spinning particle looked squashed and stretched instead of rotating.
					// Eight compares on the source corners tell a rectangle from a turned quad (the raster
					// transform has no rotation here, so a source rectangle stays one), and a turned quad goes
					// out through the general quad submission, as a triangle pair.
					const float* q1 = vertices + std::size_t(indices[element + 1]) * FloatsPerVertex;
					const float* q3 = vertices + std::size_t(indices[element + 5]) * FloatsPerVertex;
					if (q1[1] != c0[1] || q1[0] != c2[0] || q3[0] != c0[0] || q3[1] != c2[1] ||
						q1[3] != c0[3] || q1[2] != c2[2] || q3[2] != c0[2] || q3[3] != c2[3]) {
						c1 = q1;
						c3 = q3;
					}
				}

				if (c0[4] != lastColor[0] || c0[5] != lastColor[1] || c0[6] != lastColor[2] || c0[7] != lastColor[3]) {
					lastColor[0] = c0[4]; lastColor[1] = c0[5]; lastColor[2] = c0[6]; lastColor[3] = c0[7];
					state.PrimColor = PackRgba(QuantizeChannel(c0[4] * layerColor[0]),
						QuantizeChannel(c0[5] * layerColor[1]), QuantizeChannel(c0[6] * layerColor[2]),
						QuantizeChannel(c0[7] * layerColor[3]));
					ApplyDrawState(state);
				}

				if (c1 != nullptr) {
					// Corners 1, 2, 0 and 3 are the sprite corner order SubmitQuadPrimitive takes
					float px[4], py[4], pu[4], pvv[4];
					project(c1, px[0], py[0], pu[0], pvv[0]);
					project(c2, px[1], py[1], pu[1], pvv[1]);
					project(c0, px[2], py[2], pu[2], pvv[2]);
					project(c3, px[3], py[3], pu[3], pvv[3]);
					SubmitQuadPrimitive(state, px, py, pu, pvv);
					continue;
				}

				float px0 = raster.Xx * c0[0] + raster.Tx, py0 = raster.Yy * c0[1] + raster.Ty;
				float px1 = raster.Xx * c2[0] + raster.Tx, py1 = raster.Yy * c2[1] + raster.Ty;
				float u0 = c0[2] * uvScaleU, v0 = c0[3] * uvScaleV;
				float u1 = c2[2] * uvScaleU, v1 = c2[3] * uvScaleV;
				if (px0 > px1) { std::swap(px0, px1); std::swap(u0, u1); }
				if (py0 > py1) { std::swap(py0, py1); std::swap(v0, v1); }
				if (px1 - px0 < 0.01f || py1 - py0 < 0.01f) {
					continue;
				}

				// The texel coordinates go out on the rectangle's own 10.5 grid, rounded to its nearest step,
				// and the window is the integer texel box of those SAME integers: floor of the lower edge,
				// ceil of the upper. That keeps the invariant the window exists for - it covers every texel
				// the rectangle can sample; a window one texel short made the RDP sample outside what was
				// loaded and wedge with TMEM, pipe and DMA busy, a hard hang on hardware - while no longer
				// deriving it from the unrounded floats. Those carry the atlas' normalized coordinates scaled
				// back up, and with an atlas that is not a power of two wide a tile edge lands on 32.000002
				// as often as on 32: its ceil pulled in a 33rd column, the window outgrew its 1 KB TMEM slot,
				// and the upload took the synchronized path through the whole texel half instead of the
				// double-buffered one. That was 187 of castle1's ~390 tiles a frame.
				// (Texture coordinates of a tile are never negative, so adding a half rounds to nearest.)
				std::int32_t s0 = std::int32_t(u0 * 32.0f + 0.5f), t0 = std::int32_t(v0 * 32.0f + 0.5f);
				const std::int32_t s1 = std::int32_t(u1 * 32.0f + 0.5f), t1 = std::int32_t(v1 * 32.0f + 0.5f);
				std::int32_t winS0 = std::min(s0, s1) >> 5, winS1 = (std::max(s0, s1) + 31) >> 5;
				std::int32_t winT0 = std::min(t0, t1) >> 5, winT1 = (std::max(t0, t1) + 31) >> 5;
				winS0 = std::max<std::int32_t>(winS0, 0); winT0 = std::max<std::int32_t>(winT0, 0);
				winS1 = std::min<std::int32_t>(winS1, surfW); winT1 = std::min<std::int32_t>(winT1, surfH);
				if (winS1 <= winS0 || winT1 <= winT0) {
					continue;
				}
				if (!WindowFits(state.Texture, winS0, winT0, winS1, winT1)) {
					// Not a tile-sized window after all (a stretched quad); the general path knows what to do
					SubmitTexturedRect(state, px0, py0, px1, py1, u0, v0, u1, v1);
					continue;
				}
				UploadWindow(state, winS0, winT0, winS1, winT1);

				// rdpq_texture_rectangle_scaled's encoding (10.2 screen coordinates, 5.10 texel steps). Every
				// tile of a layer maps the same number of texels onto the same number of pixels, so the two
				// divisions of the steps are only done when the spans change - ~40 cycles each on this CPU
				std::int32_t x0 = std::int32_t(px0 * 4.0f), y0 = std::int32_t(py0 * 4.0f);
				std::int32_t x1 = std::int32_t(px1 * 4.0f), y1 = std::int32_t(py1 * 4.0f);
				if (x1 == x0 || y1 == y0) {
					continue;
				}
				const std::int32_t spanS = s1 - s0, spanX = x1 - x0, spanT = t1 - t0, spanY = y1 - y0;
				if (spanS != lastSpanS || spanX != lastSpanX) {
					lastSpanS = spanS; lastSpanX = spanX;
					lastDsdx = (spanS << 7) / spanX;
				}
				if (spanT != lastSpanT || spanY != lastSpanY) {
					lastSpanT = spanT; lastSpanY = spanY;
					lastDtdy = (spanT << 7) / spanY;
				}
				const std::int32_t dsdx = lastDsdx, dtdy = lastDtdy;
				// A mirrored tile runs its texels backwards from its far edge, and that edge is one step past
				// the window's last texel: started exactly there, the first column samples the edge itself -
				// clamped back onto the last texel, which then shows twice while the first one never does (or,
				// when the float edge overshot, the neighbouring tile's column). Starting one 1/32-texel step
				// inside puts every column on its own texel; the steps above stay the exact ones.
				if (dsdx < 0) { s0--; }
				if (dtdy < 0) { t0--; }
				if (x0 < 0) { s0 -= (x0 * dsdx) >> 7; x0 = 0; if (x0 >= x1) { continue; } }
				if (y0 < 0) { t0 -= (y0 * dtdy) >> 7; y0 = 0; if (y0 >= y1) { continue; } }
				if (x1 > 1024 * 4 - 1) { x1 = 1024 * 4 - 1; if (x0 >= x1) { continue; } }
				if (y1 > 1024 * 4 - 1) { y1 = 1024 * 4 - 1; if (y0 >= y1) { continue; } }
				const std::uint32_t rectStart = (TraceDrawStatistics ? std::uint32_t(get_ticks()) : 0);
				__rdpq_texture_rectangle_raw_fx(CurrentTile(), std::uint16_t(x0), std::uint16_t(y0), std::uint16_t(x1), std::uint16_t(y1),
					std::uint16_t(s0), std::uint16_t(t0), std::int16_t(dsdx), std::int16_t(dtdy));
				if (TraceDrawStatistics) { stats.Rects++; traceRectTicks += std::uint32_t(get_ticks()) - rectStart; }
			}
			return;
		}

		while (triangle < triangleCount) {
			// Quads reach here as the six element slots of two triangles, of which the fourth and fifth
			// repeat the first and third - on the indexed form through the repeated indices of the shared
			// quad pattern, so the test lands on the very same vertices either way. Recognizing that pattern
			// lets a quad go out as one primitive: SubmitQuadPrimitive draws a rectangle as a
			// TEXTURE_RECTANGLE (runs of the same tile then reuse the resident TMEM window, see
			// UploadWindow) and a turned quad - a spinning particle, see TileMap::AppendDebrisQuad - as a
			// triangle pair. Anything that doesn't match is emitted as plain triangles.
			const std::int32_t element = triangle * 3;
			const float* group = vertexAt(element);
			const bool isQuad = (triangle + 2 <= triangleCount &&
				vertexAt(element + 3)[0] == group[0] && vertexAt(element + 3)[1] == group[1] &&
				vertexAt(element + 4)[0] == vertexAt(element + 2)[0] &&
				vertexAt(element + 4)[1] == vertexAt(element + 2)[1]);

			if (group[4] != lastColor[0] || group[5] != lastColor[1] || group[6] != lastColor[2] || group[7] != lastColor[3]) {
				lastColor[0] = group[4]; lastColor[1] = group[5]; lastColor[2] = group[6]; lastColor[3] = group[7];
				state.PrimColor = PackRgba(QuantizeChannel(group[4] * layerColor[0]),
					QuantizeChannel(group[5] * layerColor[1]), QuantizeChannel(group[6] * layerColor[2]),
					QuantizeChannel(group[7] * layerColor[3]));
			}

			float px[4], py[4], pu[4], pvv[4];
			if (isQuad) {
				// Corner order of the sprite strip (v0, v1, v2, v3): slots 1, 2, 0 and 5 of the quad's six,
				// which on the indexed form are corners 1, 2, 0 and 3
				static const std::int32_t QuadOrder[4] = { 1, 2, 0, 5 };
				for (std::int32_t i = 0; i < 4; i++) {
					project(vertexAt(element + QuadOrder[i]), px[i], py[i], pu[i], pvv[i]);
				}
				SubmitQuadPrimitive(state, px, py, pu, pvv);
				triangle += 2;
			} else {
				for (std::int32_t i = 0; i < 3; i++) {
					project(vertexAt(element + i), px[i], py[i], pu[i], pvv[i]);
				}
				const float v0[5] = { px[0], py[0], pu[0], pvv[0], 1.0f };
				const float v1[5] = { px[1], py[1], pu[1], pvv[1], 1.0f };
				const float v2[5] = { px[2], py[2], pu[2], pvv[2], 1.0f };
				SubmitTexturedTriangle(state, v0, v1, v2);
				triangle++;
			}
		}
	}

	void RdpDevice::DispatchLineStrip(std::int32_t firstVertex, std::int32_t numVertices, bool separate)
	{
		// The weapon wheel arrives as a textured line strip of 4-float vertices (position.xy,
		// texcoords.uv) - the layout the MeshSprite shader's attributes declare. The RDP has no line
		// primitive, so every segment goes out as a quad half a pixel to each side of the line, which is
		// what the 1-wide GL lines this stands in for rasterize to (the same expansion the PVR makes).
		constexpr std::int32_t FloatsPerVertex = 4;
		if (numVertices < 2) {
			return;
		}

		const float* DEATH_RESTRICT vertices = ResolveVertices(firstVertex, std::size_t(numVertices), FloatsPerVertex);
		if (vertices == nullptr) {
			return;
		}

		std::int32_t binding = 0;
		const std::uint8_t* blockData = ResolveInstanceBlockData(binding);
		if (blockData == nullptr) {
			return;
		}

		RdpTexture* texture = const_cast<RdpTexture*>(_boundTextures[0]);
		if (texture == nullptr) {
			return;
		}

		const float* pvMat = ResolveProjView();
		Transform2D mvp;
		Mat4MulTransform2D(pvMat, reinterpret_cast<const float*>(blockData + kModelMatrixOffset), mvp);

		// Every vertex of the strip carries the instance colour, so it is packed once
		float color[4];
		std::memcpy(color, blockData + kColorOffset, sizeof(color));

		// The strip shares one texture, so its residency (with the base palette row for indexed assets,
		// which use it like the fonts do) is resolved once
		const RdpTexture* paletteTex = nullptr;
		if (texture->IsIndexed() || texture->NeedsPaletteBake()) {
			paletteTex = _boundTextures[1];
			if (paletteTex == nullptr || paletteTex == texture) {
				paletteTex = _paletteTexture;
			}
		}
		DrawState state;
		float uvScaleU = 1.0f, uvScaleV = 1.0f;
		if (!ResolveTextureState(state, texture, paletteTex, 0, _paletteGeneration, uvScaleU, uvScaleV)) {
			return;
		}
		MapBlendRdp(_blending.Enabled, _blending.SrcRgb, _blending.DstRgb, state);
		state.Combiner = CombModulate;
		state.PrimColor = PackColor(color);

		ApplyDrawTarget();
		if (!rdpAttached) {
			return;
		}
		ApplyScissor();
		// Every segment is drawn under the same state, so it is applied here once (see SubmitLineQuad)
		ApplyDrawState(state);

		// The NDC-to-raster mapping is folded into the transform once, like the other mesh paths
		Recti viewport;
		float rasterScaleX, rasterBiasX, rasterScaleY, rasterBiasY, pixelScale;
		ComputeRasterFold(viewport, rasterScaleX, rasterBiasX, rasterScaleY, rasterBiasY, &pixelScale);
		const Transform2D raster = {
			mvp.Xx * rasterScaleX, mvp.Xy * rasterScaleY,
			mvp.Yx * rasterScaleX, mvp.Yy * rasterScaleY,
			mvp.Tx * rasterScaleX + rasterBiasX, mvp.Ty * rasterScaleY + rasterBiasY
		};

		float prevX = raster.Xx * vertices[0] + raster.Yx * vertices[1] + raster.Tx;
		float prevY = raster.Xy * vertices[0] + raster.Yy * vertices[1] + raster.Ty;
		float prevU = vertices[2] * uvScaleU;
		float prevV = vertices[3] * uvScaleV;
		// A list of separate lines is the same segments, each from a vertex of its own instead of from the end of
		// the one before
		for (std::int32_t i = 1; i < numVertices; i += (separate ? 2 : 1)) {
			const float* v = vertices + std::size_t(i) * FloatsPerVertex;
			if (separate && i > 1) {
				const float* p = v - FloatsPerVertex;
				prevX = raster.Xx * p[0] + raster.Yx * p[1] + raster.Tx;
				prevY = raster.Xy * p[0] + raster.Yy * p[1] + raster.Ty;
				prevU = p[2] * uvScaleU;
				prevV = p[3] * uvScaleV;
			}
			const float curX = raster.Xx * v[0] + raster.Yx * v[1] + raster.Tx;
			const float curY = raster.Xy * v[0] + raster.Yy * v[1] + raster.Ty;
			const float curU = v[2] * uvScaleU;
			const float curV = v[3] * uvScaleV;

			const float dx = curX - prevX, dy = curY - prevY;
			const float len2 = dx * dx + dy * dy;
			if (len2 > 0.000001f) {
				const float len = std::sqrt(len2);
				// GL's line rasterization guarantees an unbroken one-pixel chain whatever the slope; a
				// quad exactly one pixel wide covers too few pixel centres on diagonals and the line
				// comes out dashed and dimmer. Widening by the slope's Manhattan factor (1 for axis
				// aligned, sqrt(2) at 45 degrees) restores the same continuous coverage.
				const float halfWidth = 0.5f * pixelScale * (std::abs(dx) + std::abs(dy)) / len;
				const float invLen = halfWidth / len;
				const float nx = -dy * invLen;
				const float ny = dx * invLen;

				const float px[4] = { prevX + nx, prevX - nx, curX + nx, curX - nx };
				const float py[4] = { prevY + ny, prevY - ny, curY + ny, curY - ny };
				const float pu[4] = { prevU, prevU, curU, curU };
				const float pvv[4] = { prevV, prevV, curV, curV };
				SubmitLineQuad(state, px, py, pu, pvv);
			}

			prevX = curX; prevY = curY; prevU = curU; prevV = curV;
		}
	}

	namespace
	{
		/**
			@brief Reports a program whose draws are skipped, once

			Not inlined, because the message is formatted into 8 KB of stack. In the frame of the dispatch, that put
			the variables on its two sides on the same lines of the data cache.
		*/
		DEATH_NEVER_INLINE void WarnSkippedDraws(RdpShaderProgram& program, const char* reason)
		{
			if (!program.FetchUnsupportedWarned()) {
				LOGW("Skipping draws of program \"{}\": {}", program.GetObjectLabel(), reason);
			}
		}
	}

	void RdpDevice::Dispatch(PrimitiveType primitive, std::int32_t firstVertex, std::int32_t numVertices,
		const std::uint16_t* indices, std::int32_t indexCount)
	{
		if (_currentProgram == nullptr || numVertices <= 0 || !_rdpInitialized) {
			return;
		}

		// The program's whole console identity is its effect-table entry, resolved at load from the true
		// (program, variant) the loaders plumbed in - a program without an entry has no fixed_function
		// block in its .shader file (Lighting, Blur, the Resize* family, runtime-compiled shaders, ...)
		// and keeps the logged, skipped draw
		if (TraceDrawStatistics) { stats.Dispatches++; }
		const std::uint32_t dispatchStart = (TraceDrawStatistics ? std::uint32_t(get_ticks()) : 0);
		struct DispatchTimer {
			std::uint32_t Start;
			~DispatchTimer() { if (TraceDrawStatistics) { traceDispatchTicks += std::uint32_t(get_ticks()) - Start; } }
		} dispatchTimer{dispatchStart};
		const FixedFunctionGeneratedEffect* generated = _currentProgram->GetGeneratedEffect();
		if (generated == nullptr) {
			WarnSkippedDraws(*_currentProgram, "No fixed_function effect declared by the shader");
			return;
		}

		// Moves the stack down, by under 8 KB, to the place chosen in ChooseDispatchStackPlace(). The dispatch
		// runs in a function of its own, so its frames start there however deep the caller is.
		const std::uint32_t frame = std::uint32_t(reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0)));
		void* skipped = __builtin_alloca((frame - dispatchStackPlace) & (DataCacheSize - DataCacheLineSize));
		// The allocation has no other use, which must not let the compiler drop it
		__asm__ volatile("" : : "r"(skipped));

		if (generated->Intrinsic == FixedFunctionIntrinsic::TileMapMesh) {
			// A whole tile layer arrives as one mesh instead of one command per tile
			DispatchTileMesh(primitive, firstVertex, numVertices, indices, indexCount);
		} else {
			DispatchPlaced(primitive, firstVertex, numVertices);
		}
	}

	void RdpDevice::DispatchPlaced(PrimitiveType primitive, std::int32_t firstVertex, std::int32_t numVertices)
	{
		const std::uint32_t dispatchStart = (TraceDrawStatistics ? std::uint32_t(get_ticks()) : 0);
		const FixedFunctionGeneratedEffect* generated = _currentProgram->GetGeneratedEffect();
		const FixedFunctionIntrinsic intrinsic = generated->Intrinsic;

		// The Combine draw is the direct-tier lighting hook (see the software backend)
		if (intrinsic == FixedFunctionIntrinsic::LightingCombine) {
			ApplyPendingSoftwareLighting();
			// A block that binds a stage may ALSO carry passes - the water overlay of the CombineWithWater
			// variants, whose colours and thresholds belong next to the GLSL they approximate rather than
			// duplicated in every backend. They composite over what the stage produced, so fall through to
			// the quad-family path below instead of returning.
			if (generated->Fn == nullptr) {
				return;
			}
		}

		// The weapon wheel is the one vertex-fed mesh on this tier, textured lines as a strip or as a list
		if (intrinsic == FixedFunctionIntrinsic::LineStripMesh) {
			if (primitive == PrimitiveType::LineStrip || primitive == PrimitiveType::Lines) {
				DispatchLineStrip(firstVertex, numVertices, primitive == PrimitiveType::Lines);
			} else {
				WarnSkippedDraws(*_currentProgram, "Only the line forms of the mesh pipeline are supported by the RDP dispatch");
			}
			return;
		}

		// Everything else is the procedural sprite-quad family
		const bool isQuadFamily = (generated->Fn != nullptr);
		if (!isQuadFamily || (primitive != PrimitiveType::TriangleStrip && primitive != PrimitiveType::Triangles)) {
			WarnSkippedDraws(*_currentProgram, "Effect not supported by the RDP dispatch");
			return;
		}

		std::int32_t binding = 0;
		const std::uint8_t* blockData = ResolveInstanceBlockData(binding);
		if (blockData == nullptr) {
			return;
		}

		// Everything the dispatch asks of the program's reflection is a constant of the linked program,
		// resolved ONCE at introspection (see RdpShaderProgram::DispatchFacts) - this used to re-scan the
		// reflection's name strings on every RenderCommand
		const RdpShaderProgram::DispatchFacts& facts = _currentProgram->GetDispatchFacts();
		const std::uint32_t instanceStride = facts.InstanceStride;

		const float* pv = ResolveProjView();

		// Batched programs are exactly the ones whose reflection declares a BATCH_SIZE-strided
		// InstancesBlock (non-batched programs use a flat InstanceBlock with no stride), so the reflected
		// stride IS the batching signal - no per-program identity needed
		const bool batched = (instanceStride > 0);
		std::int32_t numInstances = 1;
		if (batched) {
			numInstances = numVertices / 6;
			if (numInstances < 1) {
				numInstances = 1;
			}
		}

		// A program samples the sprite texture exactly when its reflection binds uTexture; the instance
		// layout follows the block's own reflected declaration rather than any effect identity (the
		// Transition carries texRect but samples nothing)
		const bool hasTexture = facts.HasTexture;
		const bool texturedLayout = facts.TexturedLayout;
		// Every effect that samples indexed sprites through the palette texture binds uTexturePalette in
		// its reflection, which is what UsesPalette() reports
		const bool isPaletteRemap = _currentProgram->UsesPalette();
		/*
			Nearly every draw of a frame is the plain sprite - one modulate pass carrying the instance
			colour - and the generic path spends most of an instance on machinery it then folds away again:
			a ~600-byte EffectContext, a pass descriptor, four corners, the merge slot and the general
			pass-to-state mapping, all to arrive at the two corners and the one primitive colour the RDP
			takes. Recognized at program load (see RdpShaderProgram::DispatchFacts), such an instance goes
			straight from its block to a textured rectangle below.

			The shortcut is EXACT, not an approximation of the generic path. The pass carries no offset
			colour, no screen offset and no blend of its own, so the state it would compute is the
			material's with PRIM replaced; its colour is saturated before being packed, so the gain
			combiner the generic path reaches for above 1.0 is unreachable; and an axis-aligned
			quad is exactly what SubmitQuadPrimitive() would have detected from the four corners anyway.
			A rotated or untextured instance still needs the corner geometry and keeps the generic path.
		*/
		const bool leanSprite = facts.PlainSprite;

		const FixedFunctionRequirements reqs = generated->Requirements;
		const bool needsTexelStep = ((reqs & FixedFunctionRequirements::NeedsTexelStep) == FixedFunctionRequirements::NeedsTexelStep);
		const bool needsUniforms = ((reqs & FixedFunctionRequirements::NeedsUniforms) == FixedFunctionRequirements::NeedsUniforms);
		const bool needsStripBuilder = ((reqs & FixedFunctionRequirements::NeedsStripBuilder) == FixedFunctionRequirements::NeedsStripBuilder);
		const bool needsQuadAxes = ((reqs & FixedFunctionRequirements::NeedsQuadAxes) == FixedFunctionRequirements::NeedsQuadAxes);
		const bool samplesTexture = ((reqs & FixedFunctionRequirements::SamplesTexture) == FixedFunctionRequirements::SamplesTexture);
		const std::int32_t textureUnit = facts.TextureUnit;
		RdpTexture* texture = const_cast<RdpTexture*>(hasTexture
			? _boundTextures[std::uint32_t(textureUnit) < MaxTextureUnits ? textureUnit : 0] : nullptr);
		// A program whose reflection binds a sampler with nothing bound to it can only be drawn by an
		// effect that never samples: a textured primitive would rasterize garbage, an untextured shaded
		// strip is unaffected. That is exactly what SamplesTexture records (the lighting compositor's
		// water overlay declares uTexture for a fragment stage this tier never runs).
		if (hasTexture && texture == nullptr && samplesTexture) {
			return;
		}

		// The palette to resolve indices with is whatever the material bound to the palette sampler (e.g.
		// the recolored preview palettes of the profile menu); the registered global palette is the fallback
		const RdpTexture* paletteTex = nullptr;
		if (isPaletteRemap || (texture != nullptr && (texture->IsIndexed() || texture->NeedsPaletteBake()))) {
			const std::int32_t paletteUnit = facts.PaletteUnit;
			paletteTex = (std::uint32_t(paletteUnit) < MaxTextureUnits ? _boundTextures[paletteUnit] : nullptr);
			if (paletteTex == nullptr || paletteTex == texture) {
				paletteTex = _paletteTexture;
			}
		}
		const std::uint32_t paletteVersion = (paletteTex == _paletteTexture
			? _paletteGeneration : (paletteTex != nullptr ? paletteTex->GetContentVersion() : 0));

		ApplyDrawTarget();
		if (!rdpAttached) {
			return;
		}
		ApplyScissor();

		// Bounds guard, mirroring the software device
		const std::uint32_t rangeSize = _boundUniformRanges[binding].Size;
		if (batched && rangeSize > 0 && std::uint32_t(numInstances) * instanceStride > rangeSize) {
			numInstances = std::int32_t(rangeSize / instanceStride);
		}

		// The material's own blending, shared by every instance of the draw
		DrawState material;
		MapBlendRdp(_blending.Enabled, _blending.SrcRgb, _blending.DstRgb, material);

		// Texel sizes of the sprite texture in texture space (part of the EffectContext contract),
		// derived only for effects flagged with the texel-size facility
		const float texelWidth = (needsTexelStep && hasTexture && texture->GetWidth() > 0 ? 1.0f / float(texture->GetWidth()) : 0.0f);
		const float texelHeight = (needsTexelStep && hasTexture && texture->GetHeight() > 0 ? 1.0f / float(texture->GetHeight()) : 0.0f);

		// Constant NDC-to-raster mapping, folded in once rather than reapplied for every sprite corner
		// (see ComputeRasterFold)
		Recti viewport;
		float rasterScaleX, rasterBiasX, rasterScaleY, rasterBiasY;
		ComputeRasterFold(viewport, rasterScaleX, rasterBiasX, rasterScaleY, rasterBiasY);

		// Everything of the texture state that does not depend on the instance is resolved once for the
		// whole batch; only a remap effect picks a palette row per instance and keeps the per-instance
		// path. A menu frame draws a couple hundred batched instances, and each resolution re-runs the
		// bake check, the TLUT-slot scan and the surface acquisition.
		DrawState sharedTexState = material;
		float sharedUvScaleU = 1.0f, sharedUvScaleV = 1.0f;
		if (hasTexture && !isPaletteRemap) {
			if (!ResolveTextureState(sharedTexState, texture, paletteTex, 0, paletteVersion, sharedUvScaleU, sharedUvScaleV)) {
				return;
			}
		}
		const std::uint32_t spriteLoopStart = (TraceDrawStatistics ? std::uint32_t(get_ticks()) : 0);
		if (TraceDrawStatistics) { traceSpriteSetupTicks += spriteLoopStart - dispatchStart; }
		struct SpriteLoopTimer {
			std::uint32_t Start;
			~SpriteLoopTimer() { if (TraceDrawStatistics) { traceSpriteLoopTicks += std::uint32_t(get_ticks()) - Start; } }
		} spriteLoopTimer{spriteLoopStart};

		// A batch of indexed sprites resolves its texture state per instance, because the palette row
		// comes from the instance; consecutive instances nearly always share it (one sheet, one row), and
		// the resolution - bake checks, the TLUT slot search, the surface stamp - was a measurable part of
		// the ~100 us an instance cost on this CPU. Kept for the run of the same row.
		std::int32_t lastPaletteOffset = INT32_MIN;
		DrawState lastPaletteState = material;
		float lastPaletteUvScaleU = 1.0f, lastPaletteUvScaleV = 1.0f;
		for (std::int32_t k = 0; k < numInstances; k++) {
			const std::uint8_t* inst = blockData + std::size_t(k) * (batched ? instanceStride : 0);

			Transform2D mvp;
			Mat4MulTransform2D(pv, reinterpret_cast<const float*>(inst + kModelMatrixOffset), mvp);
			float color[4];
			std::memcpy(color, inst + kColorOffset, sizeof(color));
			float texRect[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
			float spriteSize[2];
			if (texturedLayout) {
				std::memcpy(texRect, inst + kTexRectOffset, sizeof(texRect));
				std::memcpy(spriteSize, inst + kSpriteSizeOffset, sizeof(spriteSize));
			} else {
				std::memcpy(spriteSize, inst + kSpriteSizeNoTexOffset, sizeof(spriteSize));
			}

			// Select this instance's texture (and TLUT or bake) - texture coordinates on this backend
			// are texel indices of the surface, so the conversion is simply the source size. Everything
			// not depending on the instance was resolved once before the loop; only a remap effect picks
			// its palette row from the instance here.
			DrawState state = sharedTexState;
			float uvScaleU = sharedUvScaleU, uvScaleV = sharedUvScaleV;
			if (hasTexture && isPaletteRemap) {
				state = material;
				float palOffset = 0.0f;
				std::memcpy(&palOffset, inst + kPaletteOffsetOffset, sizeof(palOffset));
				const std::int32_t paletteOffset = std::int32_t(palOffset + 0.5f);
				if (paletteOffset == lastPaletteOffset) {
					state = lastPaletteState;
					uvScaleU = lastPaletteUvScaleU;
					uvScaleV = lastPaletteUvScaleV;
				} else {
					if (!ResolveTextureState(state, texture, paletteTex, paletteOffset, paletteVersion, uvScaleU, uvScaleV)) {
						continue;
					}
					lastPaletteOffset = paletteOffset;
					lastPaletteState = state;
					lastPaletteUvScaleU = uvScaleU;
					lastPaletteUvScaleV = uvScaleV;
				}
			}

			// The lean plain-sprite path: an axis-aligned quad IS a textured rectangle, so its opposite
			// corners and their texel coordinates come straight out of the transform, and the bounding box
			// the scissor cull needs is those same two corners
			if (leanSprite && state.Texture != nullptr && mvp.Xy == 0.0f && mvp.Yx == 0.0f) {
				float x0 = mvp.Tx * rasterScaleX + rasterBiasX;
				float x1 = x0 + mvp.Xx * rasterScaleX * spriteSize[0];
				float u0 = texRect[1] * uvScaleU, u1 = (texRect[0] + texRect[1]) * uvScaleU;
				// A mirrored sprite (a negative scale in the model matrix) trades the corners over, and its
				// texture coordinates travel with them, which is what keeps the flip
				if (x0 > x1) {
					std::swap(x0, x1);
					std::swap(u0, u1);
				}
				float y0 = mvp.Ty * rasterScaleY + rasterBiasY;
				float y1 = y0 + mvp.Yy * rasterScaleY * spriteSize[1];
				float v0 = texRect[3] * uvScaleV, v1 = (texRect[2] + texRect[3]) * uvScaleV;
				if (y0 > y1) {
					std::swap(y0, y1);
					std::swap(v0, v1);
				}
				if (x1 <= float(appliedScissor[0]) || x0 >= float(appliedScissor[0] + appliedScissor[2]) ||
					y1 <= float(appliedScissor[1]) || y0 >= float(appliedScissor[1] + appliedScissor[3])) {
					continue;
				}
				state.Combiner = CombModulate;
				state.EnvColor = 0;
				state.PrimColor = PackColor(color);
				if (TraceDrawStatistics) { stats.Instances++; }
				const std::uint32_t leanStart = (TraceDrawStatistics ? std::uint32_t(get_ticks()) : 0);
				SubmitSpriteRect(state, x0, y0, x1, y1, u0, v0, u1, v1);
				if (TraceDrawStatistics) { traceSpriteFnTicks += std::uint32_t(get_ticks()) - leanStart; }
				continue;
			}

			// Synthesize the four sprite corners exactly like the software FetchVertex, with the constant
			// NDC-to-raster mapping folded into the transform so a corner costs one multiply-add per axis.
			// The corner weights are 0 or 1, so the sprite's extent in raster space is just the
			// transformed axes scaled by its size, and the corners are sums of those.
			const float originX = mvp.Tx * rasterScaleX + rasterBiasX;
			const float originY = mvp.Ty * rasterScaleY + rasterBiasY;
			const float spanXx = mvp.Xx * rasterScaleX * spriteSize[0];
			const float spanXy = mvp.Xy * rasterScaleY * spriteSize[0];
			const float spanYx = mvp.Yx * rasterScaleX * spriteSize[1];
			const float spanYy = mvp.Yy * rasterScaleY * spriteSize[1];
			float px[4], py[4], pu[4], pvv[4];
			for (std::int32_t i = 0; i < 4; i++) {
				const float ax = ((i & ~1) == 0) ? 1.0f : 0.0f;
				const float ay = (i & 1) ? 1.0f : 0.0f;
				px[i] = originX + ax * spanXx + ay * spanYx;
				py[i] = originY + ax * spanXy + ay * spanYy;
				pu[i] = (ax * texRect[0] + texRect[1]) * uvScaleU;
				pvv[i] = (ay * texRect[2] + texRect[3]) * uvScaleV;
			}

			// Nothing is clipped geometrically - the RDP has a real raster scissor and it is already
			// programmed - but a quad that cannot touch the surface at all is worth not submitting
			{
				const float minX = std::min(std::min(px[0], px[1]), std::min(px[2], px[3]));
				const float maxX = std::max(std::max(px[0], px[1]), std::max(px[2], px[3]));
				const float minY = std::min(std::min(py[0], py[1]), std::min(py[2], py[3]));
				const float maxY = std::max(std::max(py[0], py[1]), std::max(py[2], py[3]));
				if (maxX <= float(appliedScissor[0]) || minX >= float(appliedScissor[0] + appliedScissor[2]) ||
					maxY <= float(appliedScissor[1]) || minY >= float(appliedScissor[1] + appliedScissor[3])) {
					continue;
				}
			}

			// The pass descriptors the per-effect functions declare are mapped onto this instance's
			// corners and the resolved RDP state through the context
			EffectContext ctx;
			ctx.InstanceColor = color;
			ctx.TexelW = texelWidth;
			ctx.TexelH = texelHeight;
			ctx.Batched = batched;
			ctx.Material = &state;
			ctx.Px = px;
			ctx.Py = py;
			ctx.Pu = pu;
			ctx.Pv = pvv;
			ctx.TexRect = texRect;
			// The optional context facilities are only wired up for effects whose static analysis says
			// they can call them; members of an unused facility are simply never read
			if (needsQuadAxes) {
				ctx.OriginX = originX;
				ctx.OriginY = originY;
				ctx.AxisXx = spanXx;
				ctx.AxisXy = spanXy;
				ctx.AxisYx = spanYx;
				ctx.AxisYy = spanYy;
			}
			ctx.Program = (needsUniforms ? _currentProgram : nullptr);
			if (needsStripBuilder) {
				ctx.UvScaleU = uvScaleU;
				ctx.UvScaleV = uvScaleV;
			}

			if (TraceDrawStatistics) { stats.Instances++; }
			const std::uint32_t fnStart = (TraceDrawStatistics ? std::uint32_t(get_ticks()) : 0);
			generated->Fn(ctx);
			// Whatever the effect accumulated into the merge slot goes out now (see SubmitQuad); an
			// instance never carries a pending pass into the next one
			ctx.FlushPendingQuad();
			if (TraceDrawStatistics) { traceSpriteFnTicks += std::uint32_t(get_ticks()) - fnStart; }
		}
	}
}
