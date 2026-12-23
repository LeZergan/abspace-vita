/*
 * Copyright (C) 2021      Andy Nguyen
 * Copyright (C) 2021      Rinnegatamante
 * Copyright (C) 2022-2023 Volodymyr Atamanenko
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

/**
 * @file  glutil.h
 * @brief OpenGL API initializer, related functions.
 */

#ifndef SOLOADER_GLUTIL_H
#define SOLOADER_GLUTIL_H

#include <stdbool.h>
#include <vitaGL.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Starts gl_init() on another core.
void gl_init_begin(void);
/// Whether vitaGL is set up; waits if it is being set up.
bool gl_init_wait(void);
void gl_init();

void gl_preload();

void gl_swap();
void gl_present(void);
void glFinish_soloader(void);

void glCompileShader_soloader(GLuint shader);

void glShaderSource_soloader(GLuint shader, GLsizei count,
                             const GLchar **string, const GLint *_length);

#ifdef __cplusplus
};
#endif

#endif // SOLOADER_GLUTIL_H
