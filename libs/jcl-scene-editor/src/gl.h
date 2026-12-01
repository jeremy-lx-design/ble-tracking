/*
 * Minimal OpenGL 3.2 core function loader (just what the editor uses),
 * resolved through glfwGetProcAddress. Avoids a glad/gl3w dependency.
 */
#pragma once

#include <stddef.h>

#include <GLFW/glfw3.h>

#ifdef _WIN32
#define GLAPI_CALL __stdcall
#else
#define GLAPI_CALL
#endif

typedef char GLchar;
typedef ptrdiff_t GLsizeiptr_t;

#ifndef GL_ARRAY_BUFFER
#define GL_ARRAY_BUFFER        0x8892
#endif
#ifndef GL_STATIC_DRAW
#define GL_STATIC_DRAW         0x88E4
#endif
#ifndef GL_DYNAMIC_DRAW
#define GL_DYNAMIC_DRAW        0x88E8
#endif
#ifndef GL_FRAGMENT_SHADER
#define GL_FRAGMENT_SHADER     0x8B30
#endif
#ifndef GL_VERTEX_SHADER
#define GL_VERTEX_SHADER       0x8B31
#endif
#ifndef GL_COMPILE_STATUS
#define GL_COMPILE_STATUS      0x8B81
#endif
#ifndef GL_LINK_STATUS
#define GL_LINK_STATUS         0x8B82
#endif
#ifndef GL_MULTISAMPLE
#define GL_MULTISAMPLE         0x809D
#endif

#define GLFN(ret, name, args) typedef ret(GLAPI_CALL *PFN_##name) args; extern PFN_##name p_##name;
GLFN(GLuint, glCreateShader, (GLenum))
GLFN(void, glShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *))
GLFN(void, glCompileShader, (GLuint))
GLFN(void, glGetShaderiv, (GLuint, GLenum, GLint *))
GLFN(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *))
GLFN(GLuint, glCreateProgram, (void))
GLFN(void, glAttachShader, (GLuint, GLuint))
GLFN(void, glBindAttribLocation, (GLuint, GLuint, const GLchar *))
GLFN(void, glLinkProgram, (GLuint))
GLFN(void, glGetProgramiv, (GLuint, GLenum, GLint *))
GLFN(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *))
GLFN(void, glDeleteShader, (GLuint))
GLFN(void, glUseProgram, (GLuint))
GLFN(GLint, glGetUniformLocation, (GLuint, const GLchar *))
GLFN(void, glUniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat *))
GLFN(void, glUniform3fv, (GLint, GLsizei, const GLfloat *))
GLFN(void, glUniform4fv, (GLint, GLsizei, const GLfloat *))
GLFN(void, glUniform1f, (GLint, GLfloat))
GLFN(void, glGenVertexArrays, (GLsizei, GLuint *))
GLFN(void, glBindVertexArray, (GLuint))
GLFN(void, glDeleteVertexArrays, (GLsizei, const GLuint *))
GLFN(void, glGenBuffers, (GLsizei, GLuint *))
GLFN(void, glBindBuffer, (GLenum, GLuint))
GLFN(void, glBufferData, (GLenum, GLsizeiptr_t, const void *, GLenum))
GLFN(void, glDeleteBuffers, (GLsizei, const GLuint *))
GLFN(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *))
GLFN(void, glEnableVertexAttribArray, (GLuint))
#undef GLFN

/* Load the function pointers. Needs a current context. Returns false if any is missing. */
int gl_load(void);

/* Compile + link a program; attribute 0 = pos, 1 = normal, 2 = color. */
GLuint gl_program(const char *vs, const char *fs);

/* A batch of colored, lit triangles or lines: 10 floats per vertex (pos, normal, rgba). */
typedef struct {
    GLuint vao, vbo;
    float *v;          /* CPU copy */
    int    n, cap;     /* vertices */
    GLenum mode;       /* GL_TRIANGLES or GL_LINES */
    int    uploaded;
} glbatch_t;

void gl_batch_init(glbatch_t *b, GLenum mode);
void gl_batch_clear(glbatch_t *b);
void gl_batch_vertex(glbatch_t *b, const float p[3], const float n[3], const float c[4]);
void gl_batch_upload(glbatch_t *b);
void gl_batch_draw(glbatch_t *b);
void gl_batch_free(glbatch_t *b);
