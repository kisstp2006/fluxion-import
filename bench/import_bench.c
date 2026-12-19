/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* What reading a model costs, the best of several runs: the file read as
 * the Zig engine's bench reads it - document, meshes, avatar - then what
 * this library makes besides: meshlets and their levels, toon data, and
 * pictures decoded and compressed. With --summary <dir> what was read is
 * written beside the Zig engine's summary of the same file, <name>.zig.txt,
 * where there is one, and each line that differs is said. With
 * --fbx <file.fbx> <file.glb> an FBX is set beside Blender's glTF of it.
 *
 *   zig build bench -- [--summary <dir>] [--runs <n>] <model>...
 *   zig build bench -- --fbx <file.fbx> <file.glb> */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "import_compare.h"
#include "fluxion_image.h"
#include "fluxion_import.h"

#if defined(_WIN32)
#include <windows.h>
static double now_ms(void)
{
    LARGE_INTEGER frequency, counter;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&counter);
    return (double)counter.QuadPart * 1000.0 / (double)frequency.QuadPart;
}
#else
static double now_ms(void)
{
    struct timespec held;
    clock_gettime(CLOCK_MONOTONIC, &held);
    return (double)held.tv_sec * 1000.0 + (double)held.tv_nsec / 1e6;
}
#endif

enum { DEFAULT_RUNS = 5, LINE_LIMIT = 4096 };

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL) return NULL;
    fseek(file, 0, SEEK_END);
    long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    uint8_t *bytes = malloc((size_t)length + 1);
    if (bytes != NULL && fread(bytes, 1, (size_t)length, file) != (size_t)length) {
        free(bytes);
        bytes = NULL;
    }
    fclose(file);
    *size = (size_t)length;
    return bytes;
}

static const char *base_name(const char *path)
{
    const char *slash = strrchr(path, '/'), *back = strrchr(path, '\\');
    const char *last = slash > back ? slash : back;
    return last != NULL ? last + 1 : path;
}

/* Each line of one file not in the other, said: how many. */
static int compare_lines(const char *ours, const char *theirs, const char *name)
{
    size_t our_size = 0, their_size = 0;
    char *our_text = (char *)read_file(ours, &our_size), *their_text = (char *)read_file(theirs, &their_size);
    if (our_text == NULL || their_text == NULL) {
        free(our_text);
        free(their_text);
        return 0;
    }
    our_text[our_size] = 0, their_text[their_size] = 0;
    int differences = 0;
    char *our_line = our_text, *their_line = their_text;
    while (*our_line != 0 || *their_line != 0) {
        char *our_end = strchr(our_line, '\n'), *their_end = strchr(their_line, '\n');
        size_t our_length = our_end != NULL ? (size_t)(our_end - our_line) : strlen(our_line);
        size_t their_length = their_end != NULL ? (size_t)(their_end - their_line) : strlen(their_line);
        if (our_length != their_length || memcmp(our_line, their_line, our_length) != 0) {
            if (differences < 20) printf("  %s: ours   %.*s\n  %s: Zig's  %.*s\n", name, (int)our_length, our_line, name, (int)their_length, their_line);
            differences++;
        }
        our_line += our_length + (our_end != NULL);
        their_line += their_length + (their_end != NULL);
    }
    free(our_text);
    free(their_text);
    return differences;
}

static int compare_fbx(const char *fbx_path, const char *gltf_path)
{
    size_t fbx_size = 0, gltf_size = 0;
    uint8_t *fbx_bytes = read_file(fbx_path, &fbx_size), *gltf_bytes = read_file(gltf_path, &gltf_size);
    if (fbx_bytes == NULL || gltf_bytes == NULL) {
        fprintf(stderr, "cannot read %s or %s\n", fbx_path, gltf_path);
        return 2;
    }
    fx_import_options options = fx_import_default_options();
    options.flags = 0;
    fx_import_scene *fbx = NULL, *gltf = NULL;
    fx_import_status first = fx_import_read(fbx_bytes, fbx_size, &options, &fbx), second = fx_import_read(gltf_bytes, gltf_size, &options, &gltf);
    if (first != FX_IMPORT_OK || second != FX_IMPORT_OK) {
        fprintf(stderr, "read: FBX %d, glTF %d\n", first, second);
        return 1;
    }
    for (uint32_t at = 0; at < fbx->note_count; at++) printf("  note: %s\n", fbx->notes[at]);
    int differences = compare_fbx_with_gltf(fbx, gltf, base_name(fbx_path));
    printf("%s: %d difference(s) from %s\n", base_name(fbx_path), differences, base_name(gltf_path));
    fx_import_free(fbx);
    fx_import_free(gltf);
    free(fbx_bytes);
    free(gltf_bytes);
    return differences != 0;
}

int main(int argc, char **argv)
{
    const char *summary_dir = NULL;
    int runs = DEFAULT_RUNS, failures = 0;
    if (argc >= 4 && strcmp(argv[1], "--fbx") == 0) return compare_fbx(argv[2], argv[3]);
    printf("%-34s %9s %9s %9s %9s %9s %9s\n", "model (fluxion-import)", "read ms", "meshlets", "lod+toon", "decode", "+mips", "compress");
    for (int at = 1; at < argc; at++) {
        if (strcmp(argv[at], "--summary") == 0 && at + 1 < argc) {
            summary_dir = argv[++at];
            continue;
        }
        if (strcmp(argv[at], "--runs") == 0 && at + 1 < argc) {
            runs = atoi(argv[++at]);
            continue;
        }
        size_t size = 0;
        uint8_t *bytes = read_file(argv[at], &size);
        if (bytes == NULL) {
            fprintf(stderr, "cannot read %s\n", argv[at]);
            failures++;
            continue;
        }
        double best[6] = { 1e30, 1e30, 1e30, 1e30, 1e30, 1e30 };
        fx_import_options options = fx_import_default_options();
        /* The file outlives each scene, as the Zig engine's does its model. */
        options.flags = FX_IMPORT_BORROW_BYTES;
        for (int run = 0; run < runs; run++) {
            fx_import_scene *scene = NULL;
            double began = now_ms();
            fx_import_status status = fx_import_read(bytes, size, &options, &scene);
            double read = now_ms() - began;
            if (status != FX_IMPORT_OK) {
                fprintf(stderr, "%s: read failed (%d)\n", argv[at], status);
                failures++;
                break;
            }
            began = now_ms();
            for (uint32_t mesh = 0; mesh < scene->mesh_count; mesh++) fx_import_process_mesh(scene, mesh, FX_IMPORT_MESHLETS);
            double meshlets = now_ms() - began;
            began = now_ms();
            for (uint32_t mesh = 0; mesh < scene->mesh_count; mesh++) fx_import_process_mesh(scene, mesh, FX_IMPORT_CLUSTER_LOD | FX_IMPORT_TOON);
            fx_import_finish_toon(scene);
            double levels = now_ms() - began;
            /* Decoding alone, as the Zig engine's bench times it, as image processing decodes. */
            fx_image_decode_options decoding = fx_image_default_decode_options();
            decoding.verify_checksums = 0;
            began = now_ms();
            for (uint32_t image = 0; image < scene->image_count; image++) {
                const fx_import_image *picture = &scene->images[image];
                fx_image_plan plan;
                if (picture->encoded == NULL || fx_image_plan_decode(picture->encoded, picture->encoded_size, &decoding, &plan) != FX_IMAGE_OK) continue;
                void *pixels = malloc((size_t)plan.pixels_size * (plan.kind == FX_IMAGE_KIND_HDR ? 4 : 1));
                void *working = plan.scratch_size > 0 ? malloc((size_t)plan.scratch_size) : NULL;
                if (plan.kind == FX_IMAGE_KIND_HDR) fx_image_decode_float(picture->encoded, picture->encoded_size, &plan, pixels, working);
                else fx_image_decode(picture->encoded, picture->encoded_size, &plan, pixels, working);
                free(pixels);
                free(working);
            }
            double decode_only = now_ms() - began;
            began = now_ms();
            for (uint32_t image = 0; image < scene->image_count; image++) fx_import_process_image(scene, image, FX_IMPORT_DECODE_IMAGES, 0);
            double decode = now_ms() - began;
            fx_import_free(scene);
            /* Compressing, on its own: a scene read again, its pictures decoded and compressed. */
            status = fx_import_read(bytes, size, &options, &scene);
            began = now_ms();
            for (uint32_t image = 0; status == FX_IMPORT_OK && image < scene->image_count; image++)
                fx_import_process_image(scene, image, FX_IMPORT_COMPRESS_IMAGES, 0);
            double compress = now_ms() - began - decode;
            fx_import_free(scene);
            double times[6] = { read, meshlets, levels, decode_only, decode, compress };
            for (int part = 0; part < 6; part++) best[part] = times[part] < best[part] ? times[part] : best[part];
        }
        printf("%-34s %9.3f %9.3f %9.3f %9.3f %9.3f %9.3f\n", base_name(argv[at]), best[0], best[1], best[2], best[3], best[4], best[5]);
        if (summary_dir != NULL) {
            fx_import_scene *scene = NULL;
            if (fx_import_read(bytes, size, &options, &scene) == FX_IMPORT_OK) {
                char ours[LINE_LIMIT], theirs[LINE_LIMIT];
                snprintf(ours, sizeof ours, "%s/%s.ours.txt", summary_dir, base_name(argv[at]));
                snprintf(theirs, sizeof theirs, "%s/%s.zig.txt", summary_dir, base_name(argv[at]));
                FILE *out = fopen(ours, "wb");
                if (out != NULL) {
                    compare_summary(scene, out);
                    fclose(out);
                }
                for (uint32_t note = 0; note < scene->note_count; note++) printf("  note: %s\n", scene->notes[note]);
                int differences = compare_lines(ours, theirs, base_name(argv[at]));
                if (differences > 0) printf("  %s: %d line(s) differ from the Zig engine's\n", base_name(argv[at]), differences);
                failures += differences > 0;
                fx_import_free(scene);
            }
        }
        free(bytes);
    }
    return failures != 0;
}
