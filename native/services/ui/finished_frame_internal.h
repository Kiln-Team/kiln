/* SPDX-License-Identifier: MIT
 * Kiln-internal (NOT core/abi, NOT kiln-abi, NOT the SDK): checked with the build stamp, never an ABI promise.
 *
 * kiln.internal.ui.finished v1 (client, since 1.1.1): the place in the game's frame where the picture of the world is finished
 * and the UI isn't on it yet (docs/re/frame-order.md; finished_frame.cpp). For kiln.screen's world effects.
 *
 * One consumer attaches its two callbacks and says with want() what it needs now. Without a want Kiln links nothing for it.
 * Both callbacks run inside the game's command executor: they record into the game's command buffer, in this order within a
 * frame, and no other pass of the game's lies between a callback and what it was called for.
 *
 *   depth    the scene's depth of the player's own view, before the upscaler. Not in a frame whose depth Kiln can't read.
 *   picture  twice. step KILN_FINISHED_READ: the finished picture may be sampled. step KILN_FINISHED_WRITE: it may be written
 *            as a storage image. The rest of the game's frame goes on from what lies there afterwards.
 *
 * The callback leaves the image in the layout it got it in and takes care of its own images. It must not block or wait. Views,
 * command buffer and records are valid inside the call only. A resource used for frame N is free once `completed` >= N.
 */
#pragma once
#include <stdint.h>

#include "kiln_api.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KILN_FINISHED_FRAME_SERVICE "kiln.internal.ui.finished"
#define KILN_FINISHED_FRAME_VERSION 1u

enum { /* want() */
    KILN_FINISHED_PICTURE = 1u,
    KILN_FINISHED_DEPTH = 2u,  /* depth as well */
    KILN_FINISHED_PLAYER = 4u, /* and where the player is in it */
};
enum { /* KilnFinishedPicture.step */
    KILN_FINISHED_READ = 1u,  /* VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL */
    KILN_FINISHED_WRITE = 2u, /* VK_IMAGE_LAYOUT_GENERAL */
};

typedef struct KilnFinishedDepth {
    uint32_t size;
    uint32_t player;                 /* 1: centre is the player's. 0: none is known, centre is 0 0 0, the camera */
    uint64_t frame, completed;
    void* cmd;                       /* VkCommandBuffer */
    void* view;                      /* VkImageView: R32 or D32 float, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL */
    uint32_t width, height;          /* the part of the image the world was drawn on */
    uint32_t tex_width, tex_height;
    float near_plane, far_plane;     /* reversed: 1 is near, 0 is far and the sky */
    float jitter[2];                 /* this frame's, in depth texels: DepthFrame's */
    float tan_x, tan_y;              /* the view's half width and half height 1 m in front of the camera */
    float centre[3];                 /* metres: x right, y up, z forward from the camera */
    uint32_t reserved;
} KilnFinishedDepth;                 /* 96 bytes */

typedef struct KilnFinishedPicture {
    uint32_t size;
    uint32_t step;                   /* KILN_FINISHED_READ, KILN_FINISHED_WRITE */
    uint64_t frame, completed;
    void* cmd;                       /* VkCommandBuffer */
    void* view;                      /* VkImageView */
    uint32_t width, height;
    uint32_t format;                 /* VkFormat */
    uint32_t hdr;                    /* 0: sRGB curve, Rec.709, up to 1. 1: sRGB curve, Rec.2020, 1 is 250 cd/m2, more is brighter */
} KilnFinishedPicture;               /* 56 bytes */

typedef struct KilnFinishedFrameState {
    uint32_t size;
    uint32_t available;              /* 1: it can run on this build, or runs */
    uint64_t frame;                  /* the last frame both steps were recorded in; 0: none yet */
    char reason[160];                /* why not, or what the last frame lacked; "" when nothing did */
} KilnFinishedFrameState;            /* 176 bytes */

typedef struct KilnFinishedFrameApi {
    KilnServiceHeader header;        /* { sizeof(KilnFinishedFrameApi), 1 } */
    /* The consumer's callbacks; both NULL: it goes (returns once no callback runs any more). One at a time. */
    KilnResult(KILN_CALL* attach)(void(KILN_CALL* depth)(const KilnFinishedDepth*, void* user),
                                  void(KILN_CALL* picture)(const KilnFinishedPicture*, void* user), void* user);
    /* What is needed from now on, KILN_FINISHED_* bits; 0: nothing. Any thread but not from a callback; the same again is free. */
    KilnResult(KILN_CALL* want)(uint32_t bits);
    KilnResult(KILN_CALL* state)(KilnFinishedFrameState* out);
} KilnFinishedFrameApi;

#ifdef __cplusplus
}
static_assert(sizeof(KilnFinishedDepth) == 96 && sizeof(KilnFinishedPicture) == 56 && sizeof(KilnFinishedFrameState) == 176);
#endif
