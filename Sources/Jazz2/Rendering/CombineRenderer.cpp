#include "CombineRenderer.h"
#include "PlayerViewport.h"
#include "../PreferencesCache.h"

#include "../../nCine/Graphics/RenderQueue.h"

#if defined(DEATH_TARGET_PSP)
#	include "../../nCine/Base/Algorithms.h"
#	include <cstring>
#else
#	include "SoftwareLightSplat.h"
#endif

#if !defined(RHI_CAP_SHADERS) || !defined(RHI_CAP_FRAMEBUFFERS)
#	include <algorithm>
#	include <cmath>
#endif

namespace Jazz2::Rendering
{
#if defined(DEATH_TARGET_PSP)
	namespace
	{
		/**
		 * @brief Adds one ring light to the lightmap on the VFPU, the PSP's counterpart of `SoftwareLighting::SplatRing()`
		 *
		 * The VFPU splat of a point light in @ref CombineRenderer::PrepareSoftwareLighting() taken to a ring: the same
		 * registers and the same branch-free quads, with the distance measured from the ring's circle - two more
		 * instructions a quad, `|dist - ring|` - and every row cut into the band on either side of the hole, as the
		 * generic splat does. The ring radius sits in S132, next to the per-row S130/S131.
		 *
		 * A quad may run up to three texels past the end of a part of the band, and those have to add exactly nothing.
		 * Past the outer edge they lie outside the band; past the left part they lie in the hole only if the hole is
		 * at least three texels wide, so a row with a narrower one is splatted whole - its hole adds nothing either.
		 */
		void SplatRingVfpu(float* lightmap, std::int32_t lmW, std::int32_t lmH, float cx, float cy, float ringLm, float rLm,
			float radiusNearNorm, float intensity, float brightness, std::int32_t* litSpans)
		{
			// Everything below is in units of the far radius, like the falloff
			const float invRLm = 1.0f / rLm;
			const float denom = (1.0f - radiusNearNorm);
			const float invDenom = (denom > 0.0f ? 1.0f / denom : 1.0e30f);
			const float ring = ringLm * invRLm;
			const float outer = ring + 1.0f;
			const float inner = ring - 1.0f;
			const float outerSq = outer * outer;
			const float innerSq = (inner > 0.0f ? inner * inner : 0.0f);

			const float outerLm = ringLm + rLm;
			const std::int32_t y0 = std::max<std::int32_t>(0, (std::int32_t)(cy - outerLm));
			const std::int32_t y1 = std::min(lmH - 1, (std::int32_t)(cy + outerLm));
			const std::int32_t bx0 = std::max<std::int32_t>(0, (std::int32_t)(cx - outerLm));
			const std::int32_t bx1 = std::min(lmW - 1, (std::int32_t)(cx + outerLm));

			alignas(16) float vfpuConstants[8] = {
				invDenom, intensity, brightness, 4.0f * invRLm,
				0.0f, invRLm, 2.0f * invRLm, 3.0f * invRLm
			};
			std::uint32_t ringBits;
			std::memcpy(&ringBits, &ring, sizeof(ringBits));
			asm volatile(
				"lv.q C100, 0(%[k])\n\t"
				"lv.q C110, 16(%[k])\n\t"
				"vone.q C120\n\t"
				"mtv %[ring], S132\n\t"
				: : [k] "r"(vfpuConstants), [ring] "r"(ringBits) : "memory");

			for (std::int32_t y = y0; y <= y1; y++) {
				const float dy = (y - cy) * invRLm;
				const float dySq = dy * dy;
				const float rowOuterSq = outerSq - dySq;
				if (rowOuterSq <= 0.0f) {
					continue;
				}
				const float halfW = std::sqrt(rowOuterSq) * rLm;
				const std::int32_t xs = std::max(bx0, (std::int32_t)nCine::ceilFast(cx - halfW));
				const std::int32_t xe = std::min(bx1, (std::int32_t)nCine::floorFast(cx + halfW));
				if (xs > xe) {
					continue;
				}
				litSpans[y * 2] = std::min(litSpans[y * 2], xs);
				litSpans[y * 2 + 1] = std::max(litSpans[y * 2 + 1], xe);

				// The texels strictly inside the hole, kept out only when there are at least three of them
				std::int32_t hs = xe + 1;
				std::int32_t he = xe;
				if (innerSq > dySq) {
					const float halfHole = std::sqrt(innerSq - dySq) * rLm;
					hs = std::max(xs, (std::int32_t)nCine::floorFast(cx - halfHole) + 1);
					he = std::min(xe, (std::int32_t)nCine::ceilFast(cx + halfHole) - 1);
					if (he - hs < 2) {
						hs = xe + 1;
						he = xe;
					}
				}

				std::uint32_t dySqBits;
				std::memcpy(&dySqBits, &dySq, sizeof(dySqBits));
				asm volatile("mtv %[dysq], S131\n\t" : : [dysq] "r"(dySqBits));

				auto splatSegment = [&](std::int32_t first, std::int32_t last, bool padIntoHole) {
					float dx = (first - cx) * invRLm;
					float* texelRow = &lightmap[((std::size_t)y * lmW + first) * 2];
					std::int32_t x = first;

					const std::int32_t count = last - first + 1;
					const std::int32_t paddedCount = (count + 3) & ~3;
					const std::int32_t quads = (padIntoHole || first + paddedCount <= lmW ? paddedCount : count) >> 2;
					if (quads > 0) {
						// A texel the padding reaches exactly on the outer edge can still come out lit after rounding
						// - fully, for a band without falloff - so the next frame's reset has to cover it too
						litSpans[y * 2 + 1] = std::max(litSpans[y * 2 + 1], first + quads * 4 - 1);

						std::uint32_t dxBits;
						std::memcpy(&dxBits, &dx, sizeof(dxBits));
						asm volatile(
							"mtv %[dx], S130\n\t"
							"vadd.q C000, C110, C130[x,x,x,x]\n\t"
							: : [dx] "r"(dxBits));
						for (std::int32_t q = 0; q < quads; q++) {
							asm volatile(
								"vmul.q C010, C000, C000\n\t"					// dx^2
								"vadd.q C010, C010, C130[y,y,y,y]\n\t"			// + dy^2
								"vsqrt.q C010, C010\n\t"							// distance from the centre
								"vsub.q C010, C010, C130[z,z,z,z]\n\t"			// - ring
								"vabs.q C010, C010\n\t"							// dist from the circle
								"vsub.q C010, C120, C010\n\t"					// 1 - dist
								"vscl.q C010, C010, S100\n\t"					// * invDenom
								"vsat0.q C010, C010\n\t"							// t = clamp(.., 0, 1)
								"vmul.q C020, C010, C010\n\t"
								"vmul.q C010, C020, C010\n\t"					// strength = t^3
								"ulv.q C200, 0(%[row])\n\t"						// [R0 G0 R1 G1]
								"ulv.q C210, 16(%[row])\n\t"						// [R2 G2 R3 G3]
								"vmul.q C220, C010[x,x,y,y], C100[y,z,y,z]\n\t"	// [s0*I s0*B s1*I s1*B]
								"vmul.q C230, C010[z,z,w,w], C100[y,z,y,z]\n\t"	// [s2*I s2*B s3*I s3*B]
								"vadd.q C200, C200, C220\n\t"
								"vadd.q C210, C210, C230\n\t"
								"usv.q C200, 0(%[row])\n\t"
								"usv.q C210, 16(%[row])\n\t"
								"vadd.q C000, C000, C100[w,w,w,w]\n\t"			// dx += 4/rLm
								: : [row] "r"(texelRow) : "memory");
							texelRow += 8;
						}
						x += quads * 4;
						dx += (float)(quads * 4) * invRLm;
					}

					// Scalar tail of a part clipped by the lightmap's right edge
					for (; x <= last; x++, texelRow += 2, dx += invRLm) {
						const float dist2 = dx * dx + dySq;
						if (dist2 >= outerSq) {
							continue;
						}
						const float t = std::min(std::max((1.0f - std::fabs(std::sqrt(dist2) - ring)) * invDenom, 0.0f), 1.0f);
						const float strength = t * t * t;
						texelRow[0] += strength * intensity;
						texelRow[1] += strength * brightness;
					}
				};

				if (hs <= he) {
					splatSegment(xs, hs - 1, true);
					splatSegment(he + 1, xe, false);
				} else {
					splatSegment(xs, xe, false);
				}
			}
		}
	}
#endif

	CombineRenderer::CombineRenderer(PlayerViewport* owner)
		: _owner(owner)
	{
		SetVisitOrderState(SceneNode::VisitOrderState::Disabled);
	}
		
	void CombineRenderer::Initialize(std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height)
	{
		_bounds = Rectf(static_cast<float>(x), static_cast<float>(y), static_cast<float>(width), static_cast<float>(height));

#if !defined(RHI_CAP_SHADERS) || !defined(RHI_CAP_FRAMEBUFFERS)
		// Software renderer and the console fixed-function tiers: the scene is rasterized straight to the screen
		// buffer and the bloom/blur chain is gated out, so the commands carry no post-processing textures. They
		// bind the compositor program (so the device recognizes the draw and runs the CPU dynamic-lighting
		// combine in its place) and a 4-vertex quad so the draw actually reaches the device in the Draw phase.
		if (_renderCommand.GetMaterial().SetShader(_owner->_levelHandler->_combineShader)) {
			_renderCommand.GetMaterial().ReserveUniformsDataMemory();
			_renderCommand.GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
		}
		// The water variant is a separate program on this tier too, because on the console backends its
		// fixed_function block is what draws the water - the plain Combine has no water description at all. The
		// software backend maps both labels onto SwEffect::Combine and keeps doing its own per-row water, so
		// binding this one there changes nothing.
		if (_renderCommandWithWater.GetMaterial().SetShader(_owner->_levelHandler->_combineWithWaterShader)) {
			_renderCommandWithWater.GetMaterial().ReserveUniformsDataMemory();
			_renderCommandWithWater.GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
		}
		_renderCommand.SetTransformation(Matrix4x4f::Translation((float)x, (float)y, 0.0f));
		_renderCommandWithWater.SetTransformation(Matrix4x4f::Translation((float)x, (float)y, 0.0f));
#else
		if (_renderCommand.GetMaterial().SetShader(_owner->_levelHandler->_combineShader)) {
			_renderCommand.GetMaterial().ReserveUniformsDataMemory();
			_renderCommand.GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
			auto* textureUniform = _renderCommand.GetMaterial().Uniform(Material::TextureUniformName);
			if (textureUniform != nullptr) {
				textureUniform->SetIntValue(0); // GL_TEXTURE0
			}
			auto* lightTexUniform = _renderCommand.GetMaterial().Uniform("uTextureLighting");
			if (lightTexUniform != nullptr) {
				lightTexUniform->SetIntValue(1); // GL_TEXTURE1
			}
			auto* blurHalfTexUniform = _renderCommand.GetMaterial().Uniform("uTextureBlurHalf");
			if (blurHalfTexUniform != nullptr) {
				blurHalfTexUniform->SetIntValue(2); // GL_TEXTURE2
			}
			auto* blurQuarterTexUniform = _renderCommand.GetMaterial().Uniform("uTextureBlurQuarter");
			if (blurQuarterTexUniform != nullptr) {
				blurQuarterTexUniform->SetIntValue(3); // GL_TEXTURE3
			}
		}

		if (_renderCommandWithWater.GetMaterial().SetShader(_owner->_levelHandler->_combineWithWaterShader)) {
			_renderCommandWithWater.GetMaterial().ReserveUniformsDataMemory();
			_renderCommandWithWater.GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
			auto* textureUniform = _renderCommandWithWater.GetMaterial().Uniform(Material::TextureUniformName);
			if (textureUniform != nullptr) {
				textureUniform->SetIntValue(0); // GL_TEXTURE0
			}
			auto* lightTexUniform = _renderCommandWithWater.GetMaterial().Uniform("uTextureLighting");
			if (lightTexUniform != nullptr) {
				lightTexUniform->SetIntValue(1); // GL_TEXTURE1
			}
			auto* blurHalfTexUniform = _renderCommandWithWater.GetMaterial().Uniform("uTextureBlurHalf");
			if (blurHalfTexUniform != nullptr) {
				blurHalfTexUniform->SetIntValue(2); // GL_TEXTURE2
			}
			auto* blurQuarterTexUniform = _renderCommandWithWater.GetMaterial().Uniform("uTextureBlurQuarter");
			if (blurQuarterTexUniform != nullptr) {
				blurQuarterTexUniform->SetIntValue(3); // GL_TEXTURE3
			}
			auto* noiseTexUniform = _renderCommandWithWater.GetMaterial().Uniform("uTextureNoise");
			if (noiseTexUniform != nullptr) {
				noiseTexUniform->SetIntValue(4); // GL_TEXTURE4
			}
		}

		_renderCommand.SetTransformation(Matrix4x4f::Translation((float)x, (float)y, 0.0f));
		_renderCommandWithWater.SetTransformation(Matrix4x4f::Translation((float)x, (float)y, 0.0f));
#endif
	}

	Rectf CombineRenderer::GetBounds() const
	{
		return _bounds;
	}

	bool CombineRenderer::OnDraw(RenderQueue& renderQueue)
	{
#if !defined(RHI_CAP_SHADERS) || !defined(RHI_CAP_FRAMEBUFFERS)
		// Software renderer and the console fixed-function tiers: the scene was rasterized straight to the
		// screen buffer and bloom stays dropped (too heavy without shaders). The lighting cannot be composited
		// here - OnDraw runs in nCine's Visit (queue-building) phase, before the scene is rasterized into the
		// screen buffer, so an in-place combine here would be overwritten when the queue is actually drawn.
		// Instead we build the lightmap now (pure CPU work) and hand it to the device; the compositor command
		// queued below is dispatched in the Draw phase - after the scene and before the HUD - where the device
		// applies the combine in place. The underwater effect is the device's own: a per-row CPU pass on the
		// software backend, the water program's fixed_function block on the console tiers.
		if (!PrepareSoftwareLighting()) {
			return false;	// Fully lit with no lights and no water: nothing to composite
		}

		// The variant is selected by the SAME test the shader path uses, so which program is bound says whether
		// this viewport has water - on the console tiers that is not cosmetic bookkeeping but the mechanism: the
		// water is a fixed_function block of the water program, and the plain Combine has none. The software
		// backend keeps its own richer per-row water from the queued light either way.
		// In the pixels the camera draws in, see PlayerViewport::GetWaterView()
		const float viewH = _owner->GetWaterViewSize().Y;
		const float viewWaterLevel = _owner->GetViewWaterLevel();
		const bool viewHasWater = (viewWaterLevel < viewH && !_owner->_levelHandler->_waterHidden);
		const bool waterProgramReady = (_owner->_levelHandler->_combineWithWaterShader != nullptr);
		// The water drawn mid-scene (see PlayerViewport::DrawWater()) leaves only the darkness above it to the plain Combine
		const bool waterInScene = _owner->IsWaterInScene();
		auto& command = (viewHasWater && !waterInScene && waterProgramReady ? _renderCommandWithWater : _renderCommand);

		// The block reads the viewport rectangle off its own quad (quad_origin/quad_axis_*), so the instance
		// block has to describe it here exactly as the shader path does - it is the only source those have
		auto* instanceBlock = command.GetMaterial().UniformBlock(Material::InstanceBlockName);
		if (instanceBlock != nullptr) {
			instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(1.0f, 0.0f, 1.0f, 0.0f);
			instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(_bounds.W, _bounds.H);
			instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(Colorf::White.Data());
		}
		// The plain Combine has the darkness above deep water too, a waterline below the view leaves it out
		auto* waterLevelUniform = command.GetMaterial().Uniform("uWaterLevel");
		if (waterLevelUniform != nullptr) {
			waterLevelUniform->SetFloatValue(viewHasWater ? viewWaterLevel / viewH : 1.0f);
		}
		if (viewHasWater) {
			// Read back by NAME on the console tiers (uniform_float(uWaterLevel) / uniform_vec4(uAmbientColor)),
			// so the water description consumes the shader's own uniforms instead of the fixed-function
			// language growing a facility per game concept. Same values the shader path's fragment stage reads.
			auto* ambientUniform = command.GetMaterial().Uniform("uAmbientColor");
			if (ambientUniform != nullptr) {
				ambientUniform->SetFloatVector(_owner->_ambientLight.Data());
			}
			// The wave and the light rays are animated and anchored to the world like the fragment stage's
			auto* timeUniform = command.GetMaterial().Uniform("uTime");
			if (timeUniform != nullptr) {
				timeUniform->SetFloatValue(_owner->_levelHandler->_elapsedFrames * 0.0018f);
			}
			auto* cameraPosUniform = command.GetMaterial().Uniform("uCameraPos");
			if (cameraPosUniform != nullptr) {
				cameraPosUniform->SetFloatValue(_owner->_cameraPos.X * _owner->_cameraScale, _owner->_cameraPos.Y * _owner->_cameraScale);
			}
		}

		renderQueue.AddCommand(&command);
		return true;
#else
		// In the pixels the camera draws in, see PlayerViewport::GetWaterView()
		const float viewH = _owner->GetWaterViewSize().Y;
		float viewWaterLevel = _owner->GetViewWaterLevel();
		bool viewHasWater = (viewWaterLevel < viewH && !_owner->_levelHandler->_waterHidden);
		// The water drawn mid-scene (see PlayerViewport::DrawWater()) leaves only the darkness above it to the plain Combine
		const bool waterInScene = (viewHasWater && _owner->IsWaterInScene());
		auto& command = (viewHasWater && !waterInScene ? _renderCommandWithWater : _renderCommand);

		command.GetMaterial().SetTexture(0, *_owner->_viewTexture);
		command.GetMaterial().SetTexture(1, *_owner->_lightingBuffer);
		if (PreferencesCache::BlurEffects) {
			// The quarter-size level does not exist at a low lighting resolution, and the half-size one takes its place
			command.GetMaterial().SetTexture(2, *_owner->_blurPass2.GetTarget());
			command.GetMaterial().SetTexture(3, *_owner->GetBlurredTarget());
		} else {
			// The darkness fades the scene toward a desaturated copy of it, which is the blurred one when there is
			// one. Without it, the scene itself stands in: an unbound sampler reads black, which dimmed every unlit
			// pixel almost to black at a low ambient level instead of leaving it as bright as the light says.
			command.GetMaterial().SetTexture(2, *_owner->_viewTexture);
			command.GetMaterial().SetTexture(3, *_owner->_viewTexture);
		}
		if (viewHasWater && !waterInScene && !PreferencesCache::LowWaterQuality) {
			command.GetMaterial().SetTexture(4, *_owner->_levelHandler->_noiseTexture);
		}

		auto* instanceBlock = command.GetMaterial().UniformBlock(Material::InstanceBlockName);
		if DEATH_UNLIKELY(instanceBlock == nullptr) {
			// The program failed to link (a driver rejected it), so none of its uniforms exist - skip the pass
			// rather than dereference them every frame
			return false;
		}
		instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(1.0f, 0.0f, 1.0f, 0.0f);
		instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(_bounds.W, _bounds.H);
		instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(Colorf::White.Data());

		command.GetMaterial().Uniform("uAmbientColor")->SetFloatVector(_owner->_ambientLight.Data());
		command.GetMaterial().Uniform("uTime")->SetFloatValue(_owner->_levelHandler->_elapsedFrames * 0.0018f);

		if (&command == &_renderCommand) {
			command.GetMaterial().Uniform("uWaterLevel")->SetFloatValue(waterInScene ? viewWaterLevel / viewH : 1.0f);
			if (waterInScene) {
				command.GetMaterial().Uniform("uWavePhase")->SetFloatVector(_owner->GetWaterView().WavePhase.Data());
			}
		} else if (viewHasWater) {
			const PlayerViewport::WaterView water = _owner->GetWaterView();
			const Vector3f& top = _owner->_levelHandler->_waterColorTop;
			const Vector3f& bottom = _owner->_levelHandler->_waterColorBottom;
			command.GetMaterial().Uniform("uWaterLevel")->SetFloatValue(viewWaterLevel / viewH);
			command.GetMaterial().Uniform("uCameraPos")->SetFloatValue(water.CameraPos.X, water.CameraPos.Y);
			command.GetMaterial().Uniform("uWavePhase")->SetFloatVector(water.WavePhase.Data());
			command.GetMaterial().Uniform("uWaterBase")->SetFloatVector(water.Base.Data());
			command.GetMaterial().Uniform("uWaterColorTop")->SetFloatValue(top.X, top.Y, top.Z, 1.0f);
			command.GetMaterial().Uniform("uWaterColorBottom")->SetFloatValue(bottom.X, bottom.Y, bottom.Z, 1.0f);
			// Only the high quality one has the light rays
			if (auto* uniform = command.GetMaterial().Uniform("uRaysBase")) {
				uniform->SetFloatValue(water.RaysBase);
			}
		}

		renderQueue.AddCommand(&command);

		return true;
#endif
	}

#if !defined(RHI_CAP_SHADERS) || !defined(RHI_CAP_FRAMEBUFFERS)

	bool CombineRenderer::PrepareSoftwareLighting()
	{
		// Water covers (part of) this viewport when the waterline is above its bottom edge - the same test the
		// shader path uses to select the CombineWithWater variant. The waterline is passed in viewport-local
		// pixels from the top edge (it may be negative when the whole view is underwater), together with the
		// shader's uTime and the camera Y that anchor the wave animation to the world.
		const float viewWaterLevel = (_owner->_levelHandler->_waterLevel - _owner->_cameraPos.Y) * _owner->_cameraScale + _bounds.H * 0.5f;
		// The water drawn mid-scene leaves only the darkness above it, once the waterline is in the top 40% of the view
		const bool waterInScene = _owner->IsWaterInScene();
		const bool viewHasWater = (viewWaterLevel < _bounds.H && !_owner->_levelHandler->_waterHidden &&
			(!waterInScene || viewWaterLevel < 0.4f * _bounds.H));
		const float waterTime = _owner->_levelHandler->_elapsedFrames * 0.0018f;

		// Collect every active light emitter, exactly like the shader-path LightingRenderer does
		_swLightsCache.clear();
		auto actors = _owner->_levelHandler->GetActors();
		std::size_t actorsCount = actors.size();
		for (std::size_t i = 0; i < actorsCount; i++) {
			actors[i]->EmitLights(_swLightsCache);
		}

		// The shader path clears the lighting buffer to (ambientLevel, 0) and blends the scene toward the
		// ambient colour by (1 - light.r). A fully-lit level with no lights therefore leaves the scene
		// untouched, so it can be skipped entirely - this keeps normal levels at full speed. With water in
		// view the combine must still run (a fully-lit water level still tints), just without a lightmap.
		const Vector2f ambientChannels = PlayerViewport::GetAmbientLightChannels(_owner->_ambientLight.W);
		const float ambientLevel = ambientChannels.X;
		const float ambientBrightness = ambientChannels.Y;
		const float ambR = _owner->_ambientLight.X;
		const float ambG = _owner->_ambientLight.Y;
		const float ambB = _owner->_ambientLight.Z;
#if defined(RHI_LIGHTING_DARKEN_ONLY)
		// A device that can only darken (see RhiFwd.h) needs no lightmap at the full ambient level even with
		// lights in view: every texel starts out fully covered and the lights only ever add to it, so all the
		// factors would come out as exactly 1 - a whole-viewport multiply that leaves every pixel as it was,
		// paid for with a map reset, the splats and the conversion every frame
		const bool fullyLit = (ambientLevel >= 0.999f);
#else
		const bool fullyLit = (ambientLevel >= 0.999f && ambientBrightness <= 0.0f && _swLightsCache.empty());
#endif
		if (fullyLit && !viewHasWater) {
			return false;
		}

		// Viewport rectangle inside the screen buffer, in the same coordinate space the scene was rasterized
		// into: rows counted from the top, like every store (see RhiFwd.h). The width/height are left unclamped
		// here; the device clamps them against the actual screen buffer when it applies the combine.
		const std::int32_t vpX = std::max<std::int32_t>(0, (std::int32_t)_bounds.X);
		const std::int32_t vpY = std::max<std::int32_t>(0, (std::int32_t)_bounds.Y);
		const std::int32_t vpW = (std::int32_t)_bounds.W;
		const std::int32_t vpH = (std::int32_t)_bounds.H;
		if (vpW <= 0 || vpH <= 0) {
			return false;
		}

		if (fullyLit) {
			// Water-only combine: no lightmap is needed, the device applies just the per-row water effect
			RHI::Device::SetPendingSoftwareLighting(nullptr, 0, 0, 1, vpX, vpY, vpW, vpH, ambR, ambG, ambB,
				true, viewWaterLevel, waterTime, _owner->_cameraPos.Y * _owner->_cameraScale
#	if defined(WITH_RHI_SOFTWARE)
				, waterInScene
#	endif
			);
			return true;
		}

		// A reduced-resolution lightmap keeps the per-light splat cheap; the combine samples it point-wise
#if defined(DEATH_TARGET_PSP)
		// The PSP takes this one step further than the consoles below, for the same two reasons that put it
		// among them and then one measurement. A sixth of a 480x272 viewport is 80x46 texels - 3680 of them
		// against the 8160 a quarter gives - so both passes over the map cost 45% of what they did.
		//
		// Measured on hardware, that pair (the splat here in the Visit phase and the conversion in the
		// device) was 3.1 ms of a 13 ms CPU frame at a quarter, and the frame has to fit inside one 16.7 ms
		// vblank interval or the console shows it twice - so this was what stood between a level and a
		// locked 60 fps. Nothing in the map has sharp detail to lose: every light is a smooth cubic falloff
		// and the map is stretched over the viewport with bilinear filtering at any scale.
		constexpr std::int32_t Scale = 6;
#elif defined(DEATH_TARGET_3DS)
		// The 3DS sits with the PSP rather than with the consoles below. An Old 3DS / 2DS - which is the
		// model to budget for, since the 804 MHz clock and the L2 cache only exist on a New one - runs its
		// Arm11 at 268 MHz, slower than the Allegrex, and has nothing like the VFPU the PSP splats with, so
		// it pays more per texel than the console that already needed a sixth. Its 400x240 viewport makes a
		// sixth 67x40 = 2680 texels, fewer even than the PSP's 80x46, and the device pass over the padded
		// texture drops with it (see ApplyPendingSoftwareLighting, which converts only the live part).
		constexpr std::int32_t Scale = 6;
#elif defined(DEATH_TARGET_N64)
		// One twelfth: a 27x20 map for the 320x240 output. The 93 MHz CPU resets, splats and (in the
		// device) converts every texel, and the cost is the lit texel count, which made this the most
		// variable item of a frame in the torch-lit castle levels - 6.5 ms of a 48 ms frame at one
		// quarter, and still 2.5 to over 10 ms at one eighth depending on how many lights were in view.
		// The map is stretched over the screen with bilinear filtering and every light is a smooth cubic
		// falloff spanning eight-plus texels even here, so a coarser map only softens the light edges.
		// It also keeps the map under 1.1 KB of IA16, which fits TMEM in one load instead of being
		// blitted in chunks.
		constexpr std::int32_t Scale = 12;
#elif defined(DEATH_TARGET_PS2)
		// A sixth, like the PSP, and for the same reason: the map is converted into a texture and DMAed into
		// video memory every frame on top of the reset and the splat here. The 597x448 viewport made a quarter
		// 150x112 texels, and the device pass over them alone measured 1.8 ms of a 10 ms frame (in PCSX2);
		// a sixth is 100x75, under half of that. A texel then covers six game pixels exactly as on the PSP,
		// and every light still spans dozens of them under bilinear filtering. It also halves the surface
		// in local memory, which the texture cache is short of: 128x128 PSMT8 is two pages and 16 KB a frame
		// across the bus, where the quarter took four pages and 32 KB (and half resolution would take 16).
		constexpr std::int32_t Scale = 6;
#elif defined(DEATH_TARGET_DREAMCAST)
		// An eighth (80x60 texels for 640x480). At a quarter the map took 13 ms in the torch-lit levels, which
		// ran at 21 to 27 ms a frame; the cost follows the texel count. The map is stretched with bilinear
		// filtering and a light falls off over 8 or more texels, so nothing sharp is lost.
		constexpr std::int32_t Scale = 8;
#elif defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_GAMECUBE)
		// The consoles pay for every texel twice on the CPU - once resetting and splatting it here, once
		// converting it into a texture in the device - and that pair of passes was the single largest cost
		// left in the frame. Quarter resolution trades a slightly softer light edge for a quarter of the
		// work; the map is stretched over the viewport with bilinear filtering either way, and the lights
		// themselves are smooth cubic falloffs with nothing sharp to lose.
		constexpr std::int32_t Scale = 4;
#elif defined(RHI_SOFTWARE_REDUCED_DETAIL)
		// Reduced detail of the software renderer (see NCINE_RHI_SOFTWARE_REDUCED_DETAIL): a texel for 8x8 pixels, as the
		// original game's cells, a sixteenth of the texels. Its combine interpolates between their centers both ways.
		constexpr std::int32_t Scale = 8;
#else
		constexpr std::int32_t Scale = 2;
#endif
		const std::int32_t lmW = (vpW + Scale - 1) / Scale;
		const std::int32_t lmH = (vpH + Scale - 1) / Scale;
		const std::size_t texelCount = (std::size_t)lmW * lmH;
		// R (intensity) starts at the ambient level everywhere; G (brightness core) starts at zero. The
		// reset writes both channels in one sequential pass - clearing the whole buffer first and then
		// striding back over it to set R touched every cache line twice for no benefit.
		//
		// A texel the lights did not reach in the last frame still holds exactly that reset, so while the map
		// keeps its size and the ambient level, only the spans they did reach are reset again. A light covers a
		// fraction of the viewport, and the full pass rewrote every texel of the map each frame - as much work as
		// the splats, and on the consoles a whole buffer's worth of cache lines on top.
		// G starts at the brightness of light above full (see PlayerViewport::GetAmbientLightChannels()), which is only
		// ever there with the ambient level at full, so the level alone still tells the reset apart
		const bool resetLitSpansOnly = (_swLitWidth == lmW && _swLitSpans.size() == std::size_t(lmH) * 2 &&
			_swLitAmbient == ambientLevel + ambientBrightness);
		_swLightmap.resize_for_overwrite(texelCount * 2);
		float* DEATH_RESTRICT lightmap = _swLightmap.data();
		if (resetLitSpansOnly) {
			for (std::int32_t y = 0; y < lmH; y++) {
				float* DEATH_RESTRICT row = lightmap + (std::size_t)y * lmW * 2;
				for (std::int32_t x = _swLitSpans[y * 2]; x <= _swLitSpans[y * 2 + 1]; x++) {
					row[x * 2] = ambientLevel;
					row[x * 2 + 1] = ambientBrightness;
				}
			}
		} else {
			for (std::size_t i = 0; i < texelCount; i++) {
				lightmap[i * 2] = ambientLevel;
				lightmap[i * 2 + 1] = ambientBrightness;
			}
			_swLitSpans.resize_for_overwrite(std::size_t(lmH) * 2);
			_swLitWidth = lmW;
			_swLitAmbient = ambientLevel + ambientBrightness;
		}
		for (std::int32_t y = 0; y < lmH; y++) {
			_swLitSpans[y * 2] = lmW;
			_swLitSpans[y * 2 + 1] = -1;
		}

		// World -> screen pixel mapping of the scene camera (orthographic, Y flipped by the projection):
		// col = (worldX - camX) * cameraScale + vpW/2; row = (camY - worldY) * cameraScale + vpH/2. The camera scale
		// is 1 in the game, only the level editor zooms. The lightmap is viewport-local (the vp origin is dropped)
		// and divided by Scale.
		const float camX = _owner->_cameraPos.X;
		const float camY = _owner->_cameraPos.Y;
		const float cameraScale = _owner->_cameraScale;
		const float halfW = vpW * 0.5f;
		const float halfH = vpH * 0.5f;

		for (const LightEmitter& light : _swLightsCache) {
			const float radiusFar = light.RadiusFar;
			if (radiusFar <= 0.0f) {
				continue;
			}
			const float radiusNearNorm = light.RadiusNear / radiusFar;
			const float denom = (1.0f - radiusNearNorm);
			// Clamp each light's contribution to be non-negative, mirroring the GL/D3D11 lighting path: that
			// buffer is an unsigned RG8 render target and blending clamps the shader's source colour to [0,1]
			// before the additive blend, so a light whose Intensity/Brightness has ramped below zero (e.g. the
			// fading player motion trail) simply adds nothing. Summing the raw negative value here instead would
			// pull the local intensity below the ambient level, darkening the scene into a black trail rather
			// than fading it out.
			const float intensity = std::max(0.0f, light.Intensity);
			const float brightness = std::max(0.0f, light.Brightness);
			// A light that has ramped to nothing still covered its whole radius, adding 0.0f to every texel
			// under it - and the clamp above is exactly what produces those: the fading player motion trail
			// ramps its Intensity down through zero and keeps emitting. Dropping them here costs one compare
			// per light and saves the entire splat of each one.
			if (intensity <= 0.0f && brightness <= 0.0f) {
				continue;
			}

			// Multiplying by the reciprocal of a compile-time constant, because dividing by one is not the
			// same thing on this hardware: 1/6 is not exactly representable, so without -ffast-math (off by
			// default here) GCC has to keep a real division, and the Allegrex has a single unpipelined
			// `div.s` of about 29 cycles. These three ran per light, and the band loop below runs the setup
			// once per band a light crosses.
			constexpr float InvScale = 1.0f / Scale;
			const float cx = ((light.Pos.X - camX) * cameraScale + halfW) * InvScale;
			const float cy = ((camY - light.Pos.Y) * cameraScale + halfH) * InvScale;
			const float rLm = radiusFar * cameraScale * InvScale;
			if (rLm < 0.5f) {
				continue;
			}
			const float ringLm = light.RingRadius * cameraScale * InvScale;
			const float extentLm = ringLm + rLm;

			// The texels a light can change are those within the bounds its splat clamps itself to, which is
			// what the next frame's reset has to cover (see above). The emitters are every actor's, most of them
			// off the screen, and a light whose bounds miss the map entirely is left out here rather than by
			// the splat, which would find it reaches no row only after setting itself up.
			const std::int32_t litX0 = std::max<std::int32_t>(0, (std::int32_t)(cx - extentLm));
			const std::int32_t litX1 = std::min(lmW - 1, (std::int32_t)(cx + extentLm));
			const std::int32_t litY0 = std::max<std::int32_t>(0, (std::int32_t)(cy - extentLm));
			const std::int32_t litY1 = std::min(lmH - 1, (std::int32_t)(cy + extentLm));
			if (litX0 > litX1 || litY0 > litY1) {
				continue;
			}

			if (ringLm > 0.0f) {
				// A ring covers only a band of its bounding box, so it widens the spans row by row itself
#if defined(DEATH_TARGET_PSP)
				SplatRingVfpu(lightmap, lmW, lmH, cx, cy, ringLm, rLm, radiusNearNorm, intensity, brightness, _swLitSpans.data());
#else
				SoftwareLighting::SplatRing(lightmap, lmW, lmH, cx, cy, ringLm, rLm, radiusNearNorm, intensity, brightness, _swLitSpans.data());
#endif
				continue;
			}

			for (std::int32_t y = litY0; y <= litY1; y++) {
				_swLitSpans[y * 2] = std::min(_swLitSpans[y * 2], litX0);
				_swLitSpans[y * 2 + 1] = std::max(_swLitSpans[y * 2 + 1], litX1);
			}

#if defined(DEATH_TARGET_PSP)
			// The PSP splats four texels at a time on the VFPU, the Allegrex's vector unit, which the main
			// thread owns through PSP_MAIN_THREAD_ATTR. A scalar loop here is bound by FPU latency, not by
			// instruction count: every texel is `add -> mul -> add -> compare -> branch` on a single-issue
			// in-order core, and `sqrt.s` costs ~58 cycles and is not pipelined, so unrolling it could not
			// have hidden anything. The vector unit computes one row segment with no branch at all, using the
			// same function of the squared distance: `clamp((1 - dist) * invDenom, 0, 1)` is 1 across the flat
			// core, 0 outside the circle (adding 0 leaves the texel bit-identical), and the cubic falloff
			// between. A light without falloff gets a huge invDenom, which gives the same 1 inside and 0
			// outside. Validated in PPSSPP against the scalar algorithm: 4,000 frames, 74 lights, worst
			// difference 1.4e-6.
			//
			// Register use: C100 = [invDenom, intensity, brightness, 4/rLm], C110 = [0, 1, 2, 3] / rLm,
			// C120 = ones; per row S130 = dx of the first lane, S131 = dy^2; C000 = the four current dx values;
			// C010/C020 temporaries; C200-C230 the eight texel floats (two RG pairs per quad) and their
			// increments. The lightmap rows are only 4-byte aligned, hence the unaligned quad load/store pair.
			const std::int32_t x0 = std::max<std::int32_t>(0, (std::int32_t)(cx - rLm));
			const std::int32_t x1 = std::min(lmW - 1, (std::int32_t)(cx + rLm));
			const std::int32_t y0 = std::max<std::int32_t>(0, (std::int32_t)(cy - rLm));
			const std::int32_t y1 = std::min(lmH - 1, (std::int32_t)(cy + rLm));

			// Both divisions the falloff needs are loop-invariant, so they become reciprocals once per
			// light instead of being issued per texel (a single unpipelined `div.s` of about 29 cycles)
			const float invRLm = 1.0f / rLm;
			const bool hasFalloff = (denom > 0.0f);
			const float invDenom = (hasFalloff ? 1.0f / denom : 0.0f);
			// Squared, so the scalar tail can recognize the light's flat core without a square root
			const float radiusNearNormSq = radiusNearNorm * radiusNearNorm;

			alignas(16) float vfpuConstants[8] = {
				(hasFalloff ? invDenom : 1.0e30f), intensity, brightness, 4.0f * invRLm,
				0.0f, invRLm, 2.0f * invRLm, 3.0f * invRLm
			};
			asm volatile(
				"lv.q C100, 0(%[k])\n\t"
				"lv.q C110, 16(%[k])\n\t"
				"vone.q C120\n\t"
				: : [k] "r"(vfpuConstants) : "memory");

			for (std::int32_t y = y0; y <= y1; y++) {
				const float dy = (y - cy) * invRLm;
				const float dySq = dy * dy;
				float dx = (x0 - cx) * invRLm;
				float* texelRow = &_swLightmap[((std::size_t)y * lmW + x0) * 2];
				std::int32_t x = x0;

				// Whole quads first. A row whose length is not a multiple of four is padded to one when the
				// extra texels still lie inside the lightmap row: they are beyond the light's bounding box, so
				// their distance exceeds 1 and the vector path adds exactly 0 to them. Only a row clipped by
				// the lightmap's right edge leaves a tail for the scalar loop below.
				const std::int32_t count = x1 - x0 + 1;
				const std::int32_t paddedCount = (count + 3) & ~3;
				const std::int32_t quads = (x0 + paddedCount <= lmW ? paddedCount : count) >> 2;
				if (quads > 0) {
					std::uint32_t dxBits, dySqBits;
					std::memcpy(&dxBits, &dx, sizeof(dxBits));
					std::memcpy(&dySqBits, &dySq, sizeof(dySqBits));
					asm volatile(
						"mtv %[dx], S130\n\t"
						"mtv %[dysq], S131\n\t"
						"vadd.q C000, C110, C130[x,x,x,x]\n\t"
						: : [dx] "r"(dxBits), [dysq] "r"(dySqBits));
					for (std::int32_t q = 0; q < quads; q++) {
						asm volatile(
							"vmul.q C010, C000, C000\n\t"					// dx^2
							"vadd.q C010, C010, C130[y,y,y,y]\n\t"			// + dy^2
							"vsqrt.q C010, C010\n\t"							// dist
							"vsub.q C010, C120, C010\n\t"					// 1 - dist
							"vscl.q C010, C010, S100\n\t"					// * invDenom
							"vsat0.q C010, C010\n\t"							// t = clamp(.., 0, 1)
							"vmul.q C020, C010, C010\n\t"
							"vmul.q C010, C020, C010\n\t"					// strength = t^3
							"ulv.q C200, 0(%[row])\n\t"						// [R0 G0 R1 G1]
							"ulv.q C210, 16(%[row])\n\t"						// [R2 G2 R3 G3]
							"vmul.q C220, C010[x,x,y,y], C100[y,z,y,z]\n\t"	// [s0*I s0*B s1*I s1*B]
							"vmul.q C230, C010[z,z,w,w], C100[y,z,y,z]\n\t"	// [s2*I s2*B s3*I s3*B]
							"vadd.q C200, C200, C220\n\t"
							"vadd.q C210, C210, C230\n\t"
							"usv.q C200, 0(%[row])\n\t"
							"usv.q C210, 16(%[row])\n\t"
							"vadd.q C000, C000, C100[w,w,w,w]\n\t"			// dx += 4/rLm
							: : [row] "r"(texelRow) : "memory");
						texelRow += 8;
					}
					x += quads * 4;
					dx += (float)(quads * 4) * invRLm;
				}

				// Scalar tail: the same falloff, `lightBlend()` in LightingFs.inc, with the flat core and the
				// outside recognized on the squared distance so they never pay for the square root
				for (; x <= x1; x++, texelRow += 2, dx += invRLm) {
					const float dist2 = dx * dx + dySq;
					if (dist2 > 1.0f) {
						continue;
					}
					if (dist2 <= radiusNearNormSq) {
						texelRow[0] += intensity;
						texelRow[1] += brightness;
						continue;
					}
					const float t = std::min((1.0f - std::sqrt(dist2)) * invDenom, 1.0f);
					const float strength = t * t * t;
					texelRow[0] += strength * intensity;
					texelRow[1] += strength * brightness;
				}
			}
#else
			// Every other console: the row-segmented scalar splat, with the platform's cheapest square root
			SoftwareLighting::SplatLight(lightmap, lmW, lmH, cx, cy, rLm, radiusNearNorm, intensity, brightness);
#endif
		}

		// Hand the finished lightmap, this viewport's rectangle and the water parameters to the software device.
		// The actual in-place combine (lit = main * (1 + 0.607 g) + 0.2 g + max(g - 0.7, 0); out = mix(lit, ambientRGB,
		// clamp(1 - r, 0, 1)), with the water tint/waves applied to the underwater rows first) runs there during
		// the Draw phase, once the scene is in the screen buffer and before the HUD. The lightmap pointer must
		// outlive this call: _swLightmap is a member reused across frames, and the device consumes the entry in
		// the same frame's Draw phase (before the next PrepareSoftwareLighting reassigns it).
		RHI::Device::SetPendingSoftwareLighting(_swLightmap.data(), lmW, lmH, Scale, vpX, vpY, vpW, vpH, ambR, ambG, ambB,
			viewHasWater, viewWaterLevel, waterTime, _owner->_cameraPos.Y * _owner->_cameraScale
#	if defined(WITH_RHI_SOFTWARE)
			, waterInScene
#	endif
		);
#if defined(RHI_LIGHTING_LIT_SPANS)
		// Outside the spans the lights reached this frame every texel holds exactly the reset value, which a device
		// that keeps its converted lightmap between frames does not have to convert again, and which the software
		// combine doesn't have to look at when it changes nothing (see RhiFwd.h)
		RHI::Device::SetPendingLightmapSpans(_swLitSpans.data(), ambientLevel, ambientBrightness);
#endif
		return true;
	}
#endif
}