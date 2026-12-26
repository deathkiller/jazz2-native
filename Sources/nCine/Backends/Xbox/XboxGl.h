#pragma once

/** @file
	@brief OpenGL 1.x of the original Xbox

	There is no OpenGL in nxdk, only the raw push buffer of the GPU (`pbkit`). [pbgl](https://github.com/fgsfdsfgs/pbgl)
	implements a large part of the fixed-function OpenGL on top of it, and this adds what the legacy OpenGL backend
	needs and pbgl doesn't have: render targets, interleaved arrays, clearing bounded by the scissor test and texture
	uploads that don't change what has been already drawn.
*/

#include <GL/gl.h>
#include <GL/glext.h>

#if defined(__cplusplus)
extern "C" {
#endif

/** @brief Starts the GPU, the video mode has to be set already. Returns `0` on success. */
int XboxGlInitialize(int swapInterval);
/** @brief Shows the back buffer on the next vertical blank and waits until the GPU has nothing to do */
void XboxGlSwapBuffers(void);
/** @brief Allocates memory the GPU can fetch vertices from, it's fast only for writing in order */
void* XboxGlAllocVertexMemory(unsigned int size);

void XboxGlGenFramebuffers(GLsizei count, GLuint* names);
void XboxGlDeleteFramebuffers(GLsizei count, const GLuint* names);
void XboxGlBindFramebuffer(GLenum target, GLuint name);
void XboxGlFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textureTarget, GLuint texture, GLint level);
GLenum XboxGlCheckFramebufferStatus(GLenum target);
void XboxGlInterleavedArrays(GLenum format, GLsizei stride, const GLvoid* pointer);
void XboxGlDrawArrays(GLenum mode, GLint first, GLsizei count);
void XboxGlBegin(GLenum mode);
void XboxGlViewport(GLint x, GLint y, GLsizei width, GLsizei height);
void XboxGlScissor(GLint x, GLint y, GLsizei width, GLsizei height);
void XboxGlClear(GLbitfield mask);
void XboxGlTexParameteri(GLenum target, GLenum name, GLint value);
void XboxGlBindTexture(GLenum target, GLuint name);
void XboxGlTexImage2D(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid* pixels);
void XboxGlTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid* pixels);

#if defined(__cplusplus)
}
#endif

#if !defined(XBOX_GL_NO_OVERRIDES)
#	define glGenFramebuffers XboxGlGenFramebuffers
#	define glDeleteFramebuffers XboxGlDeleteFramebuffers
#	define glBindFramebuffer XboxGlBindFramebuffer
#	define glFramebufferTexture2D XboxGlFramebufferTexture2D
#	define glCheckFramebufferStatus XboxGlCheckFramebufferStatus
#	define glInterleavedArrays XboxGlInterleavedArrays
#	define glDrawArrays XboxGlDrawArrays
#	define glBegin XboxGlBegin
#	define glViewport XboxGlViewport
#	define glScissor XboxGlScissor
#	define glClear XboxGlClear
#	define glTexParameteri XboxGlTexParameteri
#	define glBindTexture XboxGlBindTexture
#	define glTexImage2D XboxGlTexImage2D
#	define glTexSubImage2D XboxGlTexSubImage2D
#endif
