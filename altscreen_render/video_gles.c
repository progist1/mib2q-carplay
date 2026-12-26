/*
 * altscreen_render — GLES2 YUV420P -> RGB presenter. See video_gles.h.
 *
 * Copyright (c) 2026
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "video_gles.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef PLATFORM_QNX

#include <GLES2/gl2.h>
#include "vehicle_card.h"

#ifndef GL_UNPACK_ROW_LENGTH
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#endif

struct altr_gles {
    int sw, sh;
    GLuint prog;
    GLuint texY, texU, texV;
    int yW, yH, uW, uH, vW, vH; /* allocated texture storage; 0 until the first upload */
    int unpack_row;     /* GL_EXT_unpack_subimage */
    uint8_t *packY, *packU, *packV;
    size_t packYcap, packUcap, packVcap;
    GLint aPos, aTex, uY, uU, uV, uLuma, uChroma;
    int matrix_cs, matrix_full;   /* matrix last loaded, -1 = none */
    /* Optional vehicle data card overlay (drawn in the same pass over video). */
    GLuint card_prog;
    GLuint card_tex;
    GLint card_uTex;
    int card_w, card_h, card_x, card_y;
    int card_visible;
    long long card_poll_ms;
    char card_last_raw[192];
    uint8_t *card_buf;
    size_t card_cap;
};

static const char *CARD_FS = "precision mediump float;\n"
                             "varying vec2 vTex;\n"
                             "uniform sampler2D uTex;\n"
                             "void main(){ gl_FragColor=texture2D(uTex,vTex); }\n";

static long long mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static long long wall_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static const char *VS = "attribute vec2 aPos;\n"
                        "attribute vec2 aTex;\n"
                        "varying vec2 vTex;\n"
                        "void main(){ vTex=aTex; gl_Position=vec4(aPos,0.0,1.0); }\n";

/* YUV -> RGB with the picture's matrix (altr_yuv_matrix): BT.601 video range unless the
 * stream signals BT.709 or full range. */
static const char *FS = "precision mediump float;\n"
                        "varying vec2 vTex;\n"
                        "uniform sampler2D uY;\n"
                        "uniform sampler2D uU;\n"
                        "uniform sampler2D uV;\n"
                        "uniform vec2 uLuma;\n"     /* scale, offset */
                        "uniform vec4 uChroma;\n"   /* rv, gu, gv, bu */
                        "void main(){\n"
                        "  float y=texture2D(uY,vTex).r;\n"
                        "  float u=texture2D(uU,vTex).r-0.5;\n"
                        "  float v=texture2D(uV,vTex).r-0.5;\n"
                        "  y=uLuma.x*(y-uLuma.y);\n"
                        "  float r=y+uChroma.x*v;\n"
                        "  float g=y-uChroma.y*u-uChroma.z*v;\n"
                        "  float b=y+uChroma.w*u;\n"
                        "  gl_FragColor=vec4(r,g,b,1.0);\n"
                        "}\n";

static GLuint compile(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        GLsizei n = 0;
        glGetShaderInfoLog(s, sizeof(log), &n, log);
        fprintf(stderr, "altr_gles: shader compile failed: %.*s\n", (int)n, log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static GLuint mktex(void) {
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

altr_gles_t *altr_gles_create(int surface_w, int surface_h) {
    altr_gles_t *g = (altr_gles_t *)calloc(1, sizeof(*g));
    if (!g) return NULL;
    g->sw = surface_w;
    g->sh = surface_h;

    GLuint vs = compile(GL_VERTEX_SHADER, VS);
    GLuint fs = compile(GL_FRAGMENT_SHADER, FS);
    if (!vs || !fs) {
        free(g);
        return NULL;
    }
    g->prog = glCreateProgram();
    glAttachShader(g->prog, vs);
    glAttachShader(g->prog, fs);
    glBindAttribLocation(g->prog, 0, "aPos");
    glBindAttribLocation(g->prog, 1, "aTex");
    glLinkProgram(g->prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(g->prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        fprintf(stderr, "altr_gles: link failed\n");
        free(g);
        return NULL;
    }

    g->aPos = 0;
    g->aTex = 1;
    g->uY = glGetUniformLocation(g->prog, "uY");
    g->uU = glGetUniformLocation(g->prog, "uU");
    g->uV = glGetUniformLocation(g->prog, "uV");
    g->uLuma = glGetUniformLocation(g->prog, "uLuma");
    g->uChroma = glGetUniformLocation(g->prog, "uChroma");
    g->matrix_cs = g->matrix_full = -1;
    g->texY = mktex();
    g->texU = mktex();
    g->texV = mktex();
    {
        GLuint cvs = compile(GL_VERTEX_SHADER, VS);
        GLuint cfs = compile(GL_FRAGMENT_SHADER, CARD_FS);
        if (cvs && cfs) {
            g->card_prog = glCreateProgram();
            glAttachShader(g->card_prog, cvs);
            glAttachShader(g->card_prog, cfs);
            glBindAttribLocation(g->card_prog, 0, "aPos");
            glBindAttribLocation(g->card_prog, 1, "aTex");
            glLinkProgram(g->card_prog);
            glDeleteShader(cvs);
            glDeleteShader(cfs);
            GLint cok = 0;
            glGetProgramiv(g->card_prog, GL_LINK_STATUS, &cok);
            if (!cok) {
                glDeleteProgram(g->card_prog);
                g->card_prog = 0;
            } else {
                g->card_uTex = glGetUniformLocation(g->card_prog, "uTex");
                g->card_tex = mktex();
            }
        }
    }
    {
        const char *ext = (const char *)glGetString(GL_EXTENSIONS);
        g->unpack_row = ext && strstr(ext, "GL_EXT_unpack_subimage") != NULL;
    }

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    return g;
}

static int ensure_pack(uint8_t **buf, size_t *cap, size_t need) {
    uint8_t *n;
    if (*cap >= need) return 0;
    n = (uint8_t *)realloc(*buf, need);
    if (!n) return -1;
    *buf = n;
    *cap = need;
    return 0;
}

/* One upload per plane. Storage is allocated only when the size changes.
 * Padded FFmpeg linesizes are packed, or passed through GL_UNPACK_ROW_LENGTH
 * when the driver has GL_EXT_unpack_subimage. */
static int upload_plane(altr_gles_t *g, GLuint tex, int unit, const uint8_t *data, int stride, int w, int h,
                        int *allocW, int *allocH, uint8_t **pack, size_t *packcap) {
    const uint8_t *src = data;
    int row;
    int use_rowlen = 0;

    if (!data || w <= 0 || h <= 0 || stride < w) return -1;
    if (stride != w) {
        if (g->unpack_row) {
            use_rowlen = 1;
        } else {
            if (ensure_pack(pack, packcap, (size_t)w * (size_t)h) != 0) return -1;
            for (row = 0; row < h; row++)
                memcpy(*pack + (size_t)row * (size_t)w, data + (size_t)row * (size_t)stride, (size_t)w);
            src = *pack;
        }
    }
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (use_rowlen) glPixelStorei(GL_UNPACK_ROW_LENGTH, stride);
    if (*allocW != w || *allocH != h) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, w, h, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, src);
        *allocW = w;
        *allocH = h;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_LUMINANCE, GL_UNSIGNED_BYTE, src);
    }
    if (use_rowlen) glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    return 0;
}

int altr_gles_draw(altr_gles_t *g, const altr_frame_t *f) {
    if (!g || !f || f->width <= 0 || f->height <= 0) return -1;
    int cw = f->width >> f->chroma_shift_w;
    int ch = f->height >> f->chroma_shift_h;

    glViewport(0, 0, g->sw, g->sh);
    glClearColor(0.f, 0.f, 0.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(g->prog);

    if (upload_plane(g, g->texY, 0, f->y, f->ystride, f->width, f->height, &g->yW, &g->yH, &g->packY, &g->packYcap) !=
        0)
        return -1;
    if (upload_plane(g, g->texU, 1, f->u, f->ustride, cw, ch, &g->uW, &g->uH, &g->packU, &g->packUcap) != 0) return -1;
    if (upload_plane(g, g->texV, 2, f->v, f->vstride, cw, ch, &g->vW, &g->vH, &g->packV, &g->packVcap) != 0) return -1;
    glUniform1i(g->uY, 0);
    glUniform1i(g->uU, 1);
    glUniform1i(g->uV, 2);
    if (f->colorspace != g->matrix_cs || f->full_range != g->matrix_full) {
        altr_yuv_matrix_t m;
        altr_yuv_matrix(f->colorspace, f->full_range, &m);
        glUniform2f(g->uLuma, m.ys, m.yo);
        glUniform4f(g->uChroma, m.rv, m.gu, m.gv, m.bu);
        g->matrix_cs = f->colorspace;
        g->matrix_full = f->full_range;
    }

    /* Fill the whole cluster surface. Aspect handling (letterbox vs fill) is a
     * geometry decision the cluster integration owns; the default fills. */
    static const GLfloat pos[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    static const GLfloat tex[] = {0, 1, 1, 1, 0, 0, 1, 0};
    glVertexAttribPointer(g->aPos, 2, GL_FLOAT, GL_FALSE, 0, pos);
    glEnableVertexAttribArray(g->aPos);
    glVertexAttribPointer(g->aTex, 2, GL_FLOAT, GL_FALSE, 0, tex);
    glEnableVertexAttribArray(g->aTex);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    if (g->card_prog && g->card_tex) {
        long long now_mono = mono_ms();
        if (now_mono - g->card_poll_ms >= 250 || g->card_poll_ms == 0) {
            g->card_poll_ms = now_mono;
            FILE *cf = fopen(VEHICLE_CARD_PATH, "r");
            if (!cf) {
                g->card_visible = 0;
                g->card_last_raw[0] = '\0';
            } else {
                char raw[192];
                vehicle_card_t card;
                raw[0] = '\0';
                if (fgets(raw, sizeof(raw), cf)) {
                    fseek(cf, 0, SEEK_SET);
                    if (vehicle_card_read(cf, wall_ms(), &card)) {
                        if (strcmp(raw, g->card_last_raw) != 0 || !g->card_visible) {
                            vehicle_card_layout_t lay = vehicle_card_layout(&card, g->sw);
                            size_t need = (size_t)lay.width * (size_t)lay.height * 4u;
                            if (ensure_pack(&g->card_buf, &g->card_cap, need) == 0) {
                                memset(g->card_buf, 0, need);
                                vehicle_card_raster(g->card_buf, &lay);
                                glActiveTexture(GL_TEXTURE0);
                                glBindTexture(GL_TEXTURE_2D, g->card_tex);
                                glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, lay.width, lay.height, 0, GL_RGBA,
                                             GL_UNSIGNED_BYTE, g->card_buf);
                                g->card_x = lay.x;
                                g->card_y = lay.y;
                                g->card_w = lay.width;
                                g->card_h = lay.height;
                                g->card_visible = 1;
                                strncpy(g->card_last_raw, raw, sizeof(g->card_last_raw) - 1);
                                g->card_last_raw[sizeof(g->card_last_raw) - 1] = '\0';
                            }
                        }
                    } else {
                        g->card_visible = 0;
                    }
                } else {
                    g->card_visible = 0;
                }
                fclose(cf);
            }
        }
        if (g->card_visible && g->card_w > 0 && g->card_h > 0 && g->sw > 0 && g->sh > 0) {
            float x0 = (2.0f * g->card_x / g->sw) - 1.0f;
            float x1 = (2.0f * (g->card_x + g->card_w) / g->sw) - 1.0f;
            float y1 = 1.0f - (2.0f * g->card_y / g->sh);
            float y0 = 1.0f - (2.0f * (g->card_y + g->card_h) / g->sh);
            GLfloat cpos[] = {x0, y0, x1, y0, x0, y1, x1, y1};
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            glUseProgram(g->card_prog);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, g->card_tex);
            glUniform1i(g->card_uTex, 0);
            glVertexAttribPointer(g->aPos, 2, GL_FLOAT, GL_FALSE, 0, cpos);
            glVertexAttribPointer(g->aTex, 2, GL_FLOAT, GL_FALSE, 0, tex);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            glDisable(GL_BLEND);
        }
    }
    return 0;
}

/* Calibration ruler over the video (altr_grid_rects, also drawn by the hardware path).
 * Rectangles are in window pixels with the origin top-left; GL's is bottom-left. */
void altr_gles_draw_grid(altr_gles_t *g) {
    altr_rect_t r[ALTR_GRID_MAX_RECTS];
    int i, n;
    if (!g) return;
    n = altr_grid_rects(g->sw, g->sh, r, ALTR_GRID_MAX_RECTS);
    glEnable(GL_SCISSOR_TEST);
    for (i = 0; i < n; i++) {
        glScissor(r[i].x, g->sh - r[i].y - r[i].h, r[i].w, r[i].h);
        glClearColor(((r[i].argb >> 16) & 255u) / 255.f, ((r[i].argb >> 8) & 255u) / 255.f, (r[i].argb & 255u) / 255.f,
                     1.f);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    glDisable(GL_SCISSOR_TEST);
}

void altr_gles_resize(altr_gles_t *g, int w, int h) {
    if (g) {
        g->sw = w;
        g->sh = h;
    }
}

void altr_gles_destroy(altr_gles_t *g) {
    if (!g) return;
    if (g->texY) glDeleteTextures(1, &g->texY);
    if (g->texU) glDeleteTextures(1, &g->texU);
    if (g->texV) glDeleteTextures(1, &g->texV);
    if (g->card_tex) glDeleteTextures(1, &g->card_tex);
    if (g->card_prog) glDeleteProgram(g->card_prog);
    if (g->prog) glDeleteProgram(g->prog);
    free(g->card_buf);
    free(g->packY);
    free(g->packU);
    free(g->packV);
    free(g);
}

#else /* !PLATFORM_QNX — host stubs so decode stays testable */

struct altr_gles {
    int sw, sh;
};
altr_gles_t *altr_gles_create(int w, int h) {
    (void)w;
    (void)h;
    return NULL;
}
int altr_gles_draw(altr_gles_t *g, const altr_frame_t *f) {
    (void)g;
    (void)f;
    return -1;
}
void altr_gles_draw_grid(altr_gles_t *g) {
    (void)g;
}
void altr_gles_resize(altr_gles_t *g, int w, int h) {
    (void)g;
    (void)w;
    (void)h;
}
void altr_gles_destroy(altr_gles_t *g) {
    (void)g;
}

#endif
