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
		 * @brief Adds one ring light to the lightmap on the VFPU, the PSP version of `SoftwareLighting::SplatRing()`
		 *
		 * Works like the VFPU splat of point lights in @ref CombineRenderer::PrepareSoftwareLighting(), with the same
		 * registers and branch-free quads. The distance is measured from the circle of the ring (`|dist - ring|`, its
		 * radius is in S132), and every row is split into the parts on both sides of the hole.
		 *
		 * A quad can write up to 3 texels past the end of a part, and these have to add exactly nothing. That's
		 * always true past the outer edge, but past the left part only if the hole is at least 3 texels wide. Rows
		 * with a narrower hole are processed whole, the hole adds nothing either.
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

				// Texels strictly inside the hole, skipped only if there are at least 3 of them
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
						// A padded texel exactly on the outer edge can still be lit after rounding (fully, if there's
						// no falloff), so the reset in the next frame has to cover it too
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
		// Direct tier (software renderer and fixed-function consoles): the scene is drawn straight to the screen and
		// there's no bloom, so the commands have no post-processing textures. The compositor program tells the device
		// to run the CPU lighting combine in place of this draw, which needs a 4-vertex quad to reach the device at
		// all.
		if (_renderCommand.GetMaterial().SetShader(_owner->_levelHandler->_combineShader)) {
			_renderCommand.GetMaterial().ReserveUniformsDataMemory();
			_renderCommand.GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
		}
		// On consoles, water is drawn by the `fixed_function` block of a separate program, the plain Combine has
		// none. The software backend maps both programs to SwEffect::Combine and draws its own per-row water, so it
		// makes no difference there.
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
		// Direct tier: the scene is drawn straight to the screen and there's no bloom (too slow without shaders).
		// OnDraw() runs in the Visit phase, before the scene is rasterized, so the lighting can't be applied yet.
		// Only the lightmap is prepared here, and the device applies it when the command below is dispatched in the
		// Draw phase, after the scene and before the HUD. Water is also up to the device: a per-row CPU pass in the
		// software backend, or the `fixed_function` block of the water program on consoles.
		if (!PrepareSoftwareLighting()) {
			return false;	// Fully lit with no lights and no water: nothing to composite
		}

		// The same condition as in the shader path. On consoles, water is drawn only if the water program is
		// selected. The software backend draws its own water from the queued lighting in any case.
		// In pixels of the camera, see PlayerViewport::GetWaterView()
		const float viewH = _owner->GetWaterViewSize().Y;
		const float viewWaterLevel = _owner->GetViewWaterLevel();
		const bool viewHasWater = (viewWaterLevel < viewH && !_owner->_levelHandler->_waterHidden);
		const bool waterProgramReady = (_owner->_levelHandler->_combineWithWaterShader != nullptr);
		// If water is drawn mid-scene (see PlayerViewport::DrawWater()), the plain Combine adds only the darkness
		// above it
		const bool waterInScene = _owner->IsWaterInScene();
		auto& command = (viewHasWater && !waterInScene && waterProgramReady ? _renderCommandWithWater : _renderCommand);

		// The `fixed_function` block gets the viewport rectangle only from its quad (quad_origin/quad_axis_*), so the
		// instance block has to describe it the same way as in the shader path
		auto* instanceBlock = command.GetMaterial().UniformBlock(Material::InstanceBlockName);
		if (instanceBlock != nullptr) {
			instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(1.0f, 0.0f, 1.0f, 0.0f);
			instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(_bounds.W, _bounds.H);
			instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(Colorf::White.Data());
		}
		// The plain Combine also draws the darkness above deep water, a waterline below the view disables it
		auto* waterLevelUniform = command.GetMaterial().Uniform("uWaterLevel");
		if (waterLevelUniform != nullptr) {
			waterLevelUniform->SetFloatValue(viewHasWater ? viewWaterLevel / viewH : 1.0f);
		}
		if (viewHasWater) {
			// Consoles read these uniforms by name (uniform_float(uWaterLevel) / uniform_vec4(uAmbientColor)), so the
			// fixed-function language needs no special support for water. The values are the same as in the shader
			// path.
			auto* ambientUniform = command.GetMaterial().Uniform("uAmbientColor");
			if (ambientUniform != nullptr) {
				ambientUniform->SetFloatVector(_owner->_ambientLight.Data());
			}
			// Waves and light rays are animated and anchored to the world as in the shader path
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
		// In pixels of the camera, see PlayerViewport::GetWaterView()
		const float viewH = _owner->GetWaterViewSize().Y;
		float viewWaterLevel = _owner->GetViewWaterLevel();
		bool viewHasWater = (viewWaterLevel < viewH && !_owner->_levelHandler->_waterHidden);
		// If water is drawn mid-scene (see PlayerViewport::DrawWater()), the plain Combine adds only the darkness
		// above it
		const bool waterInScene = (viewHasWater && _owner->IsWaterInScene());
		auto& command = (viewHasWater && !waterInScene ? _renderCommandWithWater : _renderCommand);

		command.GetMaterial().SetTexture(0, *_owner->_viewTexture);
		command.GetMaterial().SetTexture(1, *_owner->_lightingBuffer);
		if (PreferencesCache::BlurEffects) {
			// The quarter-size level doesn't exist at a low lighting resolution, the half-size one is used instead
			command.GetMaterial().SetTexture(2, *_owner->_blurPass2.GetTarget());
			command.GetMaterial().SetTexture(3, *_owner->GetBlurredTarget());
		} else {
			// Darkness fades the scene to its desaturated blurred copy. Without blur, the scene itself is used,
			// because an unbound sampler returns black, which made unlit pixels almost black at a low ambient level.
			command.GetMaterial().SetTexture(2, *_owner->_viewTexture);
			command.GetMaterial().SetTexture(3, *_owner->_viewTexture);
		}
		if (viewHasWater && !waterInScene && !PreferencesCache::LowWaterQuality) {
			command.GetMaterial().SetTexture(4, *_owner->_levelHandler->_noiseTexture);
		}

		auto* instanceBlock = command.GetMaterial().UniformBlock(Material::InstanceBlockName);
		if DEATH_UNLIKELY(instanceBlock == nullptr) {
			// The driver rejected the program, so it has no uniforms and the pass has to be skipped
			return false;
		}
		instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(1.0f, 0.0f, 1.0f, 0.0f);
		instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(_bounds.W, _bounds.H);
		instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(Colorf::White.Data());

		command.GetMaterial().Uniform("uAmbientColor")->SetFloatVector(_owner->GetShownAmbientLight().Data());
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
			// Only the high-quality variant has light rays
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
		// Water is visible if the waterline is above the bottom edge of the viewport, the same condition as in the
		// shader path. The waterline is in viewport pixels from the top edge (negative if the whole view is
		// underwater). The time and the camera Y anchor the waves to the world.
		const float viewWaterLevel = (_owner->_levelHandler->_waterLevel - _owner->_cameraPos.Y) * _owner->_cameraScale + _bounds.H * 0.5f;
		// Water drawn mid-scene leaves only the darkness above it, visible once the waterline is in the top 40% of
		// the view
		const bool waterInScene = _owner->IsWaterInScene();
		const bool viewHasWater = (viewWaterLevel < _bounds.H && !_owner->_levelHandler->_waterHidden &&
			(!waterInScene || viewWaterLevel < 0.4f * _bounds.H));
		const float waterTime = _owner->_levelHandler->_elapsedFrames * 0.0018f;

		// Collect all active lights, like LightingRenderer in the shader path
		_swLightsCache.clear();
		auto actors = _owner->_levelHandler->GetActors();
		std::size_t actorsCount = actors.size();
		for (std::size_t i = 0; i < actorsCount; i++) {
			if (!actors[i]->IsAsleep()) {
				actors[i]->EmitLights(_swLightsCache);
			}
		}

		// The shader path clears the lighting buffer to (ambientLevel, 0) and blends the scene to the ambient color
		// by (1 - light.r). A fully lit level without lights doesn't change the scene, so it can be skipped. With
		// water in view, the combine still has to run (even a fully lit level is tinted), just without a lightmap.
		const Vector2f ambientChannels = PlayerViewport::GetAmbientLightChannels(_owner->_ambientLight.W);
		const float ambientLevel = ambientChannels.X;
		const float ambientBrightness = ambientChannels.Y;
		const float ambR = _owner->_ambientLight.X;
		const float ambG = _owner->_ambientLight.Y;
		const float ambB = _owner->_ambientLight.Z;
#if defined(RHI_LIGHTING_DARKEN_ONLY)
		// Lights only add to the lightmap, so if the ambient level is full and the device can only darken (see
		// RhiFwd.h), all factors would be exactly 1. The lightmap can be skipped then, even with lights in view.
		const bool fullyLit = (ambientLevel >= 0.999f);
#else
		const bool fullyLit = (ambientLevel >= 0.999f && ambientBrightness <= 0.0f && _swLightsCache.empty());
#endif
		if (fullyLit && !viewHasWater) {
			return false;
		}

		// Viewport rectangle in the screen buffer, rows are counted from the top (see RhiFwd.h). The device clamps
		// its width and height later.
		const std::int32_t vpX = std::max<std::int32_t>(0, (std::int32_t)_bounds.X);
		const std::int32_t vpY = std::max<std::int32_t>(0, (std::int32_t)_bounds.Y);
		const std::int32_t vpW = (std::int32_t)_bounds.W;
		const std::int32_t vpH = (std::int32_t)_bounds.H;
		if (vpW <= 0 || vpH <= 0) {
			return false;
		}

		if (fullyLit) {
			// Only the per-row water effect is needed, so there's no lightmap
			RHI::Device::SetPendingSoftwareLighting(nullptr, 0, 0, 1, vpX, vpY, vpW, vpH, ambR, ambG, ambB,
				true, viewWaterLevel, waterTime, _owner->_cameraPos.Y * _owner->_cameraScale
#	if defined(WITH_RHI_SOFTWARE)
				, waterInScene
#	endif
			);
			return true;
		}

		// The lightmap has a reduced resolution, because its cost depends on the number of texels: they are reset and
		// lit here, and then the device converts them into a texture. Little detail is lost, because every light is a
		// smooth cubic falloff and consoles stretch the map with bilinear filtering (the software combine samples it
		// point-wise).
#if defined(DEATH_TARGET_PSP)
		// 80x46 texels for 480x272, 45% of the cost of Scale 4. There, both passes took 3.1 ms of a 13 ms CPU frame
		// (measured on hardware), and the frame has to fit into one 16.7 ms vblank interval to keep 60 fps.
		constexpr std::int32_t Scale = 6;
#elif defined(DEATH_TARGET_3DS)
		// 67x40 texels for 400x240. The CPU of Old 3DS / 2DS (268 MHz ARM11) is slower than the one in PSP and has no
		// VFPU, so every texel costs more. The device converts only the used part of the padded texture (see
		// ApplyPendingSoftwareLighting).
		constexpr std::int32_t Scale = 6;
#elif defined(DEATH_TARGET_N64)
		// 27x20 texels for 320x240. Lit texels are expensive on the 93 MHz CPU: in castle levels with torches, Scale
		// 4 took 6.5 ms of a 48 ms frame, and Scale 8 still 2.5 to over 10 ms depending on the number of lights. A
		// light still spans at least 8 texels, so only its edges are softer. The map also fits into TMEM in one load
		// (under 1.1 KB of IA16).
		constexpr std::int32_t Scale = 12;
#elif defined(DEATH_TARGET_PS2)
		// 100x75 texels for 597x448. The map is also sent to video memory by DMA every frame. With Scale 4 (150x112),
		// the device pass alone took 1.8 ms of a 10 ms frame (in PCSX2), this is less than half of that. It also
		// halves the texture: 128x128 PSMT8 takes 2 pages of local memory and 16 KB per frame, instead of 4 pages and
		// 32 KB.
		constexpr std::int32_t Scale = 6;
#elif defined(DEATH_TARGET_DREAMCAST)
		// 80x60 texels for 640x480. With Scale 4, the map took 13 ms in levels with torches, which ran at 21 to 27 ms
		// per frame. A light still spans at least 8 texels.
		constexpr std::int32_t Scale = 8;
#elif defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_GAMECUBE) || defined(DEATH_TARGET_XBOX) || defined(DEATH_TARGET_XBOX360)
		// Both passes over the map were the largest remaining cost of a frame. This is a quarter of the work of Scale
		// 2, for slightly softer light edges.
		constexpr std::int32_t Scale = 4;
#elif defined(RHI_SOFTWARE_REDUCED_DETAIL)
		// One texel per 8x8 pixels, like cells in the original game, and 1/16 of the texels (see
		// NCINE_RHI_SOFTWARE_REDUCED_DETAIL). The combine interpolates between their centers in both directions.
		constexpr std::int32_t Scale = 8;
#else
		constexpr std::int32_t Scale = 2;
#endif
		const std::int32_t lmW = (vpW + Scale - 1) / Scale;
		const std::int32_t lmH = (vpH + Scale - 1) / Scale;
#if defined(RHI_LIGHTING_FIXED_POINT)
		_swLightmap.Reset(lmW, lmH, _swLightsCache.size(), ambientLevel, ambientBrightness);
#else
		const std::size_t texelCount = (std::size_t)lmW * lmH;
		// R (intensity) starts at the ambient level, and G (brightness) at the brightness of light above full (see
		// PlayerViewport::GetAmbientLightChannels()). Both are written in one pass, so every cache line is touched
		// only once.
		//
		// Texels not reached by lights in the last frame still have these values. If the map size and the ambient
		// level didn't change, only the spans reached by lights are reset, which is usually a small part of the map.
		// G is non-zero only if the ambient level is full, so their sum is enough to detect a change.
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
#endif

		// World to screen mapping of the scene camera (orthographic, Y flipped by the projection):
		//  - col = (worldX - camX) * cameraScale + vpW/2
		//  - row = (camY - worldY) * cameraScale + vpH/2
		// The camera scale is 1 in the game, only the level editor zooms. The lightmap is relative to the viewport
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
			// Negative values are clamped to 0, as blending into the unsigned RG8 buffer does in the shader path.
			// Otherwise, fading lights (e.g., the motion trail of the player) would darken the scene below the
			// ambient level.
			const float intensity = std::max(0.0f, light.Intensity);
			const float brightness = std::max(0.0f, light.Brightness);
			// Fully faded lights add nothing, but would still cost a whole splat
			if (intensity <= 0.0f && brightness <= 0.0f) {
				continue;
			}

			// Multiply by the reciprocal, because GCC can't do it by itself without -ffast-math (1/6 isn't exact),
			// and a division takes about 29 cycles on the Allegrex and isn't pipelined
			constexpr float InvScale = 1.0f / Scale;
			const float cx = ((light.Pos.X - camX) * cameraScale + halfW) * InvScale;
			const float cy = ((camY - light.Pos.Y) * cameraScale + halfH) * InvScale;
			const float rLm = radiusFar * cameraScale * InvScale;
			if (rLm < 0.5f) {
				continue;
			}
			const float ringLm = light.RingRadius * cameraScale * InvScale;
			const float extentLm = ringLm + rLm;

#if defined(RHI_LIGHTING_FIXED_POINT)
			// Most lights are off the screen
			if (cx + extentLm < 0.0f || cx - extentLm > (float)lmW || cy + extentLm < 0.0f || cy - extentLm > (float)lmH) {
				continue;
			}
			const float radiusNearNorm = light.RadiusNear / radiusFar;
			if (ringLm > 0.0f) {
				_swLightmap.SplatRing(cx, cy, ringLm, rLm, radiusNearNorm, intensity, brightness);
			} else {
				_swLightmap.SplatLight(cx, cy, rLm, radiusNearNorm, intensity, brightness);
			}
#else
			// Texels this light can change, which the reset in the next frame has to cover (see above). Most lights
			// are off the screen, so those that miss the whole map are skipped before any further setup.
			const std::int32_t litX0 = std::max<std::int32_t>(0, (std::int32_t)(cx - extentLm));
			const std::int32_t litX1 = std::min(lmW - 1, (std::int32_t)(cx + extentLm));
			const std::int32_t litY0 = std::max<std::int32_t>(0, (std::int32_t)(cy - extentLm));
			const std::int32_t litY1 = std::min(lmH - 1, (std::int32_t)(cy + extentLm));
			if (litX0 > litX1 || litY0 > litY1) {
				continue;
			}
			const float radiusNearNorm = light.RadiusNear / radiusFar;
			const float denom = (1.0f - radiusNearNorm);

			if (ringLm > 0.0f) {
				// A ring covers only a part of its bounding box, so it updates the spans row by row itself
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
			// PSP processes 4 texels at a time on the VFPU (the main thread owns it through PSP_MAIN_THREAD_ATTR). A
			// scalar loop is limited by FPU latency: `sqrt.s` takes ~58 cycles and isn't pipelined, so unrolling
			// wouldn't help. The vector version has no branches: `clamp((1 - dist) * invDenom, 0, 1)` is 1 in the
			// flat core, 0 outside the circle (which leaves the texel unchanged), and it's cubed for the falloff in
			// between. A light without falloff has a huge invDenom, so it's 1 inside and 0 outside. The worst
			// difference from the scalar version was 1.4e-6 (in PPSSPP, 4,000 frames, 74 lights).
			//
			// Registers:
			//  - C100 = [invDenom, intensity, brightness, 4/rLm], C110 = [0, 1, 2, 3] / rLm, C120 = ones
			//  - S130 = dx of the first lane, S131 = dy^2 (both set per row), C000 = the current 4 dx values
			//  - C010/C020 = temporaries, C200-C230 = 8 texel floats (two RG pairs per quad) and their increments
			// Rows of the lightmap are only 4-byte aligned, so unaligned quad loads and stores are used.
			const std::int32_t x0 = std::max<std::int32_t>(0, (std::int32_t)(cx - rLm));
			const std::int32_t x1 = std::min(lmW - 1, (std::int32_t)(cx + rLm));
			const std::int32_t y0 = std::max<std::int32_t>(0, (std::int32_t)(cy - rLm));
			const std::int32_t y1 = std::min(lmH - 1, (std::int32_t)(cy + rLm));

			// Reciprocals are computed once per light, a division per texel would be slow (see above)
			const float invRLm = 1.0f / rLm;
			const bool hasFalloff = (denom > 0.0f);
			const float invDenom = (hasFalloff ? 1.0f / denom : 0.0f);
			// Squared, so the scalar tail can detect the flat core without a square root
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

				// Whole quads first. A row is padded to a multiple of 4 if it still fits into the lightmap row, the
				// extra texels are outside of the light, so exactly 0 is added to them. Only rows clipped by the
				// right edge leave a tail for the scalar loop.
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

				// Scalar tail with the same falloff as `lightBlend()` in LightingFs.inc. The flat core and the
				// outside are detected by the squared distance, so they don't need the square root.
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
			// Other platforms use the splat by row segments from SoftwareLightSplat.h
			SoftwareLighting::SplatLight(lightmap, lmW, lmH, cx, cy, rLm, radiusNearNorm, intensity, brightness);
#endif
#endif
		}

		// Pass the lightmap, the viewport rectangle and the water parameters to the device. It applies the combine in
		// the Draw phase, after the scene and before the HUD (water tint and waves are applied to the underwater rows
		// first):
		//  - lit = main * (1 + 0.607 g) + 0.2 g + max(g - 0.7, 0)
		//  - out = mix(lit, ambientRGB, clamp(1 - r, 0, 1))
		// The lightmap has to stay valid until then. It's a member reused across frames, and the device is done with
		// it before the next PrepareSoftwareLighting() changes it.
#if defined(RHI_LIGHTING_FIXED_POINT)
		const std::uint64_t* lightmap = _swLightmap.GetTexels();
#endif
		RHI::Device::SetPendingSoftwareLighting(lightmap, lmW, lmH, Scale, vpX, vpY, vpW, vpH, ambR, ambG, ambB,
			viewHasWater, viewWaterLevel, waterTime, _owner->_cameraPos.Y * _owner->_cameraScale
#	if defined(WITH_RHI_SOFTWARE)
			, waterInScene
#	endif
		);
#if defined(RHI_LIGHTING_LIT_SPANS)
		// Texels outside the spans reached by lights have exactly the reset value. A device that keeps its converted
		// lightmap between frames doesn't have to convert them again, and the software combine can skip them if they
		// change nothing (see RhiFwd.h).
		RHI::Device::SetPendingLightmapSpans(_swLitSpans.data(), ambientLevel, ambientBrightness);
#endif
		return true;
	}
#endif
}