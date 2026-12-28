#pragma once

#include "RdpShaderTypes.h"
#include "../RhiUniformNameHash.h"

#include <cstdint>
#include <vector>

#include <Containers/String.h>
#include <Containers/StringView.h>

using namespace Death::Containers;

namespace nCine::RHI::RDP
{
	/** @brief Copies 32-bit words, small copies are not worth the call of `std::memcpy()` */
	inline void CopyWords(void* dest, const void* src, std::uint32_t count)
	{
		typedef std::uint32_t __attribute__((__may_alias__)) AliasedWord;

		AliasedWord* d = static_cast<AliasedWord*>(dest);
		const AliasedWord* s = static_cast<const AliasedWord*>(src);
		for (; count >= 4; count -= 4, d += 4, s += 4) {
			const std::uint32_t w0 = s[0], w1 = s[1], w2 = s[2], w3 = s[3];
			d[0] = w0;
			d[1] = w1;
			d[2] = w2;
			d[3] = w3;
		}
		for (; count > 0; count--) {
			*d++ = *s++;
		}
	}

	/**
		@brief Caches the host-side value of a single uniform (aliased as `RHI::UniformCache`)

		Mirrors the OpenGL backend's uniform cache: it holds a pointer into a shared host data buffer and
		the `Set*` methods that write values into it, plus a dirty flag. For a loose uniform, @ref
		CommitValue() publishes the value pointer to the owning shader program so the C++ effects can read
		it at draw time (the software equivalent of a `glUniform*` upload). For a uniform living inside a
		block, committing is a no-op — the whole block is published by @ref RdpShaderUniformBlocks.
	*/
	class RdpUniformCache
	{
	public:
		RdpUniformCache()
			: _uniform(nullptr), _dataPointer(nullptr), _isDirty(false), _isFloat(false), _componentCount(0) {}
		explicit RdpUniformCache(const RdpUniform* uniform)
			: _uniform(uniform), _dataPointer(nullptr), _isDirty(false), _isFloat(uniform->IsFloat()),
				_componentCount(std::uint8_t(uniform->GetComponentCount())) {}

		inline const RdpUniform* GetUniform() const {
			return _uniform;
		}
		inline std::uint8_t* GetDataPointer() const {
			return _dataPointer;
		}
		inline void SetDataPointer(std::uint8_t* dataPointer) {
			_dataPointer = dataPointer;
		}

		const float* GetFloatVector() const;
		float GetFloatValue(std::uint32_t index) const;
		const std::int32_t* GetIntVector() const;
		std::int32_t GetIntValue(std::uint32_t index) const;

		// The float setters are inline, because every sprite that moves goes through them in every frame
		inline bool SetFloatVector(const float* vec) {
			float* data = BeginFloats(_componentCount);
			if (data == nullptr) {
				return false;
			}
			CopyWords(data, vec, _componentCount);
			return true;
		}
		inline bool SetFloatValue(float v0) {
			float* data = BeginFloats(1);
			if (data == nullptr) {
				return false;
			}
			data[0] = v0;
			return true;
		}
		inline bool SetFloatValue(float v0, float v1) {
			float* data = BeginFloats(2);
			if (data == nullptr) {
				return false;
			}
			data[0] = v0;
			data[1] = v1;
			return true;
		}
		inline bool SetFloatValue(float v0, float v1, float v2) {
			float* data = BeginFloats(3);
			if (data == nullptr) {
				return false;
			}
			data[0] = v0;
			data[1] = v1;
			data[2] = v2;
			return true;
		}
		inline bool SetFloatValue(float v0, float v1, float v2, float v3) {
			float* data = BeginFloats(4);
			if (data == nullptr) {
				return false;
			}
			data[0] = v0;
			data[1] = v1;
			data[2] = v2;
			data[3] = v3;
			return true;
		}
		bool SetIntVector(const std::int32_t* vec);
		bool SetIntValue(std::int32_t v0);
		bool SetIntValue(std::int32_t v0, std::int32_t v1);
		bool SetIntValue(std::int32_t v0, std::int32_t v1, std::int32_t v2);
		bool SetIntValue(std::int32_t v0, std::int32_t v1, std::int32_t v2, std::int32_t v3);

		inline bool IsDirty() const {
			return _isDirty;
		}
		inline void SetDirty(bool isDirty) {
			_isDirty = isDirty;
		}
		/** @brief Publishes a dirty loose-uniform value to the owning program; a no-op for block members */
		bool CommitValue();

	private:
		const RdpUniform* _uniform;
		std::uint8_t* _dataPointer;
		bool _isDirty;
		// Constants of the uniform, kept here so that a write does not have to look at it
		bool _isFloat;
		std::uint8_t _componentCount;

		// Returns the memory to write a float value to, or `nullptr` if the uniform is of another type
		inline float* BeginFloats(std::uint32_t componentCount) {
			if (!_isFloat || _componentCount != componentCount || _dataPointer == nullptr) {
				return nullptr;
			}
			_isDirty = true;
			return reinterpret_cast<float*>(_dataPointer);
		}

		bool CheckInt() const;
		bool CheckComponents(std::uint32_t requiredComponents) const;
	};

	/**
		@brief Caches the contents of a uniform block (aliased as `RHI::UniformBlockCache`)

		Holds a pointer into a shared host data buffer mirroring the block's std140 layout and a @ref
		RdpUniformCache for each member, each pointing at its member offset within that buffer. The block is
		uploaded as one contiguous range by @ref RdpShaderUniformBlocks.
	*/
	class RdpUniformBlockCache
	{
	public:
		RdpUniformBlockCache()
			: _uniformBlock(nullptr), _dataPointer(nullptr), _usedSize(0) {}
		explicit RdpUniformBlockCache(RdpUniformBlock* uniformBlock);

		inline const RdpUniformBlock* GetUniformBlock() const {
			return _uniformBlock;
		}
		std::uint32_t GetIndex() const;
		std::int32_t GetBindingIndex() const;
		std::int32_t GetSize() const;
		std::uint8_t GetAlignAmount() const;

		inline std::uint8_t* GetDataPointer() {
			return _dataPointer;
		}
		inline const std::uint8_t* GetDataPointer() const {
			return _dataPointer;
		}
		void SetDataPointer(std::uint8_t* dataPointer);

		inline std::int32_t GetUsedSize() const {
			return _usedSize;
		}
		void SetUsedSize(std::int32_t usedSize);

		bool CopyData(std::uint32_t destIndex, const std::uint8_t* src, std::uint32_t numBytes);
		inline bool CopyData(const std::uint8_t* src) {
			return CopyData(0, src, std::uint32_t(_usedSize));
		}

		/** @brief Returns the member uniform cache with the specified name, or `nullptr` if not found */
		RdpUniformCache* GetUniform(StringView name);
		void SetBlockBinding(std::int32_t blockBinding);

	private:
		RdpUniformBlock* _uniformBlock;
		std::uint8_t* _dataPointer;
		std::int32_t _usedSize;

		struct NamedCache
		{
			String Name;
			RdpUniformCache Cache;
		};
		std::vector<NamedCache> _uniformCaches;
		// Name fingerprints of _uniformCaches, in the same order and kept in their own contiguous array
		// so a lookup touches only these few bytes (see HashUniformName)
		std::vector<std::uint32_t> _uniformNameHashes;
	};
}
