#pragma once

#if (defined(WITH_XENON) && defined(WITH_RHI_LEGACYGL)) || defined(DOXYGEN_GENERATING_OUTPUT)

/** @file
	@brief OpenGL 1.x of the Xbox 360

	There is no OpenGL in libxenon, only its own interface to the GPU (`xenos/xe.h`), which is close to Direct3D 9.
	This implements the part of OpenGL the legacy OpenGL backend needs on top of it. It's not a general implementation,
	e.g., only 2D orthographic projection, RGBA textures and texture environments of the backend are supported.
*/

#include <cstdint>

#if !defined(DOXYGEN_GENERATING_OUTPUT)

typedef std::uint32_t GLenum;
typedef std::uint32_t GLbitfield;
typedef std::uint32_t GLuint;
typedef std::int32_t GLint;
typedef std::int32_t GLsizei;
typedef std::uint8_t GLboolean;
typedef std::uint8_t GLubyte;
typedef float GLfloat;
typedef float GLclampf;
typedef double GLdouble;
typedef void GLvoid;

#define GL_FALSE 0
#define GL_TRUE 1
#define GL_NO_ERROR 0

#define GL_LINE_STRIP 0x0003
#define GL_TRIANGLES 0x0004
#define GL_TRIANGLE_STRIP 0x0005
#define GL_QUADS 0x0007

#define GL_ZERO 0
#define GL_ONE 1
#define GL_SRC_COLOR 0x0300
#define GL_ONE_MINUS_SRC_COLOR 0x0301
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_DST_ALPHA 0x0304
#define GL_ONE_MINUS_DST_ALPHA 0x0305
#define GL_DST_COLOR 0x0306
#define GL_ONE_MINUS_DST_COLOR 0x0307

#define GL_DEPTH_BUFFER_BIT 0x00000100
#define GL_STENCIL_BUFFER_BIT 0x00000400
#define GL_COLOR_BUFFER_BIT 0x00004000

#define GL_CULL_FACE 0x0B44
#define GL_LIGHTING 0x0B50
#define GL_FOG 0x0B60
#define GL_DEPTH_TEST 0x0B71
#define GL_ALPHA_TEST 0x0BC0
#define GL_BLEND 0x0BE2
#define GL_SCISSOR_TEST 0x0C11
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_MAX_TEXTURE_SIZE 0x0D33
#define GL_TEXTURE_2D 0x0DE1
#define GL_UNSIGNED_BYTE 0x1401
#define GL_MODELVIEW 0x1700
#define GL_PROJECTION 0x1701
#define GL_TEXTURE 0x1702
#define GL_RGBA 0x1908
#define GL_SMOOTH 0x1D01
#define GL_REPLACE 0x1E01

#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_EXTENSIONS 0x1F03

#define GL_MODULATE 0x2100
#define GL_TEXTURE_ENV_MODE 0x2200
#define GL_TEXTURE_ENV_COLOR 0x2201
#define GL_TEXTURE_ENV 0x2300

#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_REPEAT 0x2901
#define GL_T2F_C4UB_V3F 0x2A29
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_MIRRORED_REPEAT 0x8370
#define GL_COMBINE_RGB 0x8571
#define GL_RGB_SCALE 0x8573
#define GL_INTERPOLATE 0x8575

#define GL_FRAMEBUFFER 0x8D40
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_FRAMEBUFFER_UNSUPPORTED 0x8CDD

void glEnable(GLenum cap);
void glDisable(GLenum cap);
void glBlendFunc(GLenum src, GLenum dst);
void glDepthMask(GLboolean flag);
void glShadeModel(GLenum mode);
void glPixelStorei(GLenum name, GLint value);
void glGetIntegerv(GLenum name, GLint* values);
const GLubyte* glGetString(GLenum name);
GLenum glGetError();

void glViewport(GLint x, GLint y, GLsizei width, GLsizei height);
void glScissor(GLint x, GLint y, GLsizei width, GLsizei height);
void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
void glClear(GLbitfield mask);

void glMatrixMode(GLenum mode);
void glLoadIdentity();
void glScalef(GLfloat x, GLfloat y, GLfloat z);
void glOrtho(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble zNear, GLdouble zFar);

void glGenTextures(GLsizei count, GLuint* names);
void glDeleteTextures(GLsizei count, const GLuint* names);
void glBindTexture(GLenum target, GLuint name);
void glTexParameteri(GLenum target, GLenum name, GLint value);
void glTexEnvi(GLenum target, GLenum name, GLint value);
void glTexEnvf(GLenum target, GLenum name, GLfloat value);
void glTexEnvfv(GLenum target, GLenum name, const GLfloat* values);
void glTexImage2D(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid* pixels);
void glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid* pixels);
void glCopyTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height);

void glInterleavedArrays(GLenum format, GLsizei stride, const GLvoid* pointer);
void glDrawArrays(GLenum mode, GLint first, GLsizei count);
void glBegin(GLenum mode);
void glEnd();
void glColor4ubv(const GLubyte* color);
void glTexCoord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q);
void glVertex3f(GLfloat x, GLfloat y, GLfloat z);

void glGenFramebuffers(GLsizei count, GLuint* names);
void glDeleteFramebuffers(GLsizei count, const GLuint* names);
void glBindFramebuffer(GLenum target, GLuint name);
void glFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textureTarget, GLuint texture, GLint level);
GLenum glCheckFramebufferStatus(GLenum target);

#endif

namespace nCine::Backends
{
	/** @brief Starts the GPU, the video mode has to be set already */
	void XenonGlInitialize();
	/** @brief Shows the rendered frame on the next vertical blank and waits until the GPU has nothing to do */
	void XenonGlSwapBuffers();
}

#endif
