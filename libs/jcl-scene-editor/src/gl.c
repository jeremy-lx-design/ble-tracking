#include "gl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GLFN(ret, name, args) PFN_##name p_##name;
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

int gl_load(void)
{
    int ok = 1;
#define LOAD(name)                                                   \
    do {                                                             \
        p_##name = (PFN_##name)glfwGetProcAddress(#name);            \
        if (!p_##name) { fprintf(stderr, "GL: missing %s\n", #name); ok = 0; } \
    } while (0)
    LOAD(glCreateShader); LOAD(glShaderSource); LOAD(glCompileShader); LOAD(glGetShaderiv);
    LOAD(glGetShaderInfoLog); LOAD(glCreateProgram); LOAD(glAttachShader); LOAD(glBindAttribLocation);
    LOAD(glLinkProgram); LOAD(glGetProgramiv); LOAD(glGetProgramInfoLog); LOAD(glDeleteShader);
    LOAD(glUseProgram); LOAD(glGetUniformLocation); LOAD(glUniformMatrix4fv); LOAD(glUniform3fv);
    LOAD(glUniform4fv); LOAD(glUniform1f); LOAD(glGenVertexArrays); LOAD(glBindVertexArray);
    LOAD(glDeleteVertexArrays); LOAD(glGenBuffers); LOAD(glBindBuffer); LOAD(glBufferData);
    LOAD(glDeleteBuffers); LOAD(glVertexAttribPointer); LOAD(glEnableVertexAttribArray);
#undef LOAD
    return ok;
}

static GLuint compile(GLenum type, const char *src)
{
    GLuint s = p_glCreateShader(type);
    p_glShaderSource(s, 1, &src, NULL);
    p_glCompileShader(s);
    GLint ok = 0;
    p_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        p_glGetShaderInfoLog(s, sizeof(log), NULL, log);
        fprintf(stderr, "shader: %s\n", log);
    }
    return s;
}

GLuint gl_program(const char *vs, const char *fs)
{
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    GLuint p = p_glCreateProgram();
    p_glAttachShader(p, v);
    p_glAttachShader(p, f);
    p_glBindAttribLocation(p, 0, "aPos");
    p_glBindAttribLocation(p, 1, "aNormal");
    p_glBindAttribLocation(p, 2, "aColor");
    p_glLinkProgram(p);
    GLint ok = 0;
    p_glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        p_glGetProgramInfoLog(p, sizeof(log), NULL, log);
        fprintf(stderr, "program: %s\n", log);
    }
    p_glDeleteShader(v);
    p_glDeleteShader(f);
    return p;
}

void gl_batch_init(glbatch_t *b, GLenum mode)
{
    memset(b, 0, sizeof(*b));
    b->mode = mode;
    p_glGenVertexArrays(1, &b->vao);
    p_glGenBuffers(1, &b->vbo);
    p_glBindVertexArray(b->vao);
    p_glBindBuffer(GL_ARRAY_BUFFER, b->vbo);
    p_glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 40, (void *)0);
    p_glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 40, (void *)12);
    p_glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 40, (void *)24);
    p_glEnableVertexAttribArray(0);
    p_glEnableVertexAttribArray(1);
    p_glEnableVertexAttribArray(2);
    p_glBindVertexArray(0);
}

void gl_batch_clear(glbatch_t *b)
{
    b->n = 0;
    b->uploaded = 0;
}

void gl_batch_vertex(glbatch_t *b, const float p[3], const float n[3], const float c[4])
{
    if (b->n == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 4096;
        b->v = realloc(b->v, sizeof(float) * 10 * (size_t)b->cap);
    }
    float *d = b->v + 10 * b->n++;
    memcpy(d, p, 12);
    memcpy(d + 3, n, 12);
    memcpy(d + 6, c, 16);
}

void gl_batch_upload(glbatch_t *b)
{
    p_glBindBuffer(GL_ARRAY_BUFFER, b->vbo);
    p_glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr_t)(sizeof(float) * 10 * (size_t)b->n), b->v, GL_DYNAMIC_DRAW);
    b->uploaded = 1;
}

void gl_batch_draw(glbatch_t *b)
{
    if (!b->n) return;
    if (!b->uploaded) gl_batch_upload(b);
    p_glBindVertexArray(b->vao);
    glDrawArrays(b->mode, 0, b->n);
    p_glBindVertexArray(0);
}

void gl_batch_free(glbatch_t *b)
{
    if (b->vbo) p_glDeleteBuffers(1, &b->vbo);
    if (b->vao) p_glDeleteVertexArrays(1, &b->vao);
    free(b->v);
    memset(b, 0, sizeof(*b));
}
