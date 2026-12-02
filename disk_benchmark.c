#if defined(__APPLE__)
/* En macOS, _POSIX_C_SOURCE oculta clock_gettime/CLOCK_MONOTONIC;
   _DARWIN_C_SOURCE expone las APIs POSIX completas de Darwin. */
#define _DARWIN_C_SOURCE
#elif !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <io.h>
#else
#include <sys/statvfs.h>
#include <unistd.h>
#endif

#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MIB (1024ULL * 1024ULL)
#define KIB 1024ULL

static double seconds_now(void) {
#ifdef _WIN32
    static LARGE_INTEGER frequency;
    LARGE_INTEGER counter;
    if (frequency.QuadPart == 0) QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&counter);
    return (double)counter.QuadPart / (double)frequency.QuadPart;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        perror("clock_gettime");
        exit(EXIT_FAILURE);
    }
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
#endif
}

static int seek_to(FILE *file, uint64_t offset) {
#ifdef _WIN32
    return _fseeki64(file, (__int64)offset, SEEK_SET);
#else
    return fseeko(file, (off_t)offset, SEEK_SET);
#endif
}

static int sync_file(FILE *file) {
    if (fflush(file) != 0) return -1;
#ifdef _WIN32
    return _commit(_fileno(file));
#else
    return fsync(fileno(file));
#endif
}

static uint64_t free_space(const char *path) {
#ifdef _WIN32
    ULARGE_INTEGER available;
    if (!GetDiskFreeSpaceExA(path, &available, NULL, NULL)) return 0;
    return (uint64_t)available.QuadPart;
#else
    struct statvfs info;
    if (statvfs(path, &info) != 0) return 0;
    return (uint64_t)info.f_bavail * (uint64_t)info.f_frsize;
#endif
}

static int parse_positive(const char *text, uint64_t *value) {
    char *end = NULL;
    unsigned long long parsed;
    if (text == NULL || *text == '\0' || text[0] == '-') return 0;
    errno = 0;
    parsed = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || parsed == 0) return 0;
    *value = (uint64_t)parsed;
    return 1;
}

static void usage(const char *program) {
    fprintf(stderr, "Uso: %s archivo tamano_mb bloque_kb lecturas salida.csv\n", program);
    fprintf(stderr, "Ejemplo: %s prueba.bin 8192 1024 1000 resultados.csv\n", program);
}

int main(int argc, char **argv) {
    const char *file_name, *csv_name;
    uint64_t size_mb, block_kb, random_reads;
    uint64_t file_size, block_size, blocks, checksum = 0, i;
    unsigned char *buffer = NULL;
    FILE *file = NULL, *csv = NULL;
    double start, create_s, sequential_s, random_s, delete_s;
    uint64_t free_bytes;

    if (argc != 6 || !parse_positive(argv[2], &size_mb) ||
        !parse_positive(argv[3], &block_kb) || !parse_positive(argv[4], &random_reads)) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }
    file_name = argv[1];
    csv_name = argv[5];
    file_size = size_mb * MIB;
    block_size = block_kb * KIB;
    if (file_size / MIB != size_mb || block_size / KIB != block_kb || block_size > file_size ||
        block_size > (uint64_t)SIZE_MAX) {
        fprintf(stderr, "Tamano invalido.\n");
        return EXIT_FAILURE;
    }
    free_bytes = free_space(".");
    if (free_bytes != 0 && file_size >= (free_bytes * 85ULL) / 100ULL) {
        fprintf(stderr, "El archivo no deja el 15%% de espacio libre recomendado.\n");
        return EXIT_FAILURE;
    }
    buffer = (unsigned char *)malloc((size_t)block_size);
    if (buffer == NULL) {
        fprintf(stderr, "No se pudo reservar el bloque de memoria.\n");
        return EXIT_FAILURE;
    }
    for (i = 0; i < block_size; ++i) buffer[i] = (unsigned char)(i % 251U);
    blocks = (file_size + block_size - 1) / block_size;

    printf("Archivo: %s | Tamano: %" PRIu64 " MiB | Bloque: %" PRIu64 " KiB\n",
           file_name, size_mb, block_kb);

    start = seconds_now();
    file = fopen(file_name, "wb+");
    if (file == NULL) {
        fprintf(stderr, "No se pudo crear %s: %s\n", file_name, strerror(errno));
        free(buffer);
        return EXIT_FAILURE;
    }
    for (i = 0; i < blocks; ++i) {
        uint64_t amount = block_size;
        if (i == blocks - 1 && file_size % block_size != 0) amount = file_size % block_size;
        if (fwrite(buffer, 1, (size_t)amount, file) != (size_t)amount) {
            fprintf(stderr, "Error escribiendo %s: %s\n", file_name, strerror(errno));
            fclose(file); remove(file_name); free(buffer); return EXIT_FAILURE;
        }
    }
    if (sync_file(file) != 0) {
        fprintf(stderr, "No se pudo sincronizar %s: %s\n", file_name, strerror(errno));
        fclose(file); remove(file_name); free(buffer); return EXIT_FAILURE;
    }
    create_s = seconds_now() - start;

    start = seconds_now();
    if (seek_to(file, 0) != 0) {
        fprintf(stderr, "No se pudo iniciar la lectura secuencial.\n");
        fclose(file); remove(file_name); free(buffer); return EXIT_FAILURE;
    }
    for (i = 0; i < blocks; ++i) {
        uint64_t amount = block_size;
        if (i == blocks - 1 && file_size % block_size != 0) amount = file_size % block_size;
        if (fread(buffer, 1, (size_t)amount, file) != (size_t)amount) {
            fprintf(stderr, "Error en lectura secuencial.\n");
            fclose(file); remove(file_name); free(buffer); return EXIT_FAILURE;
        }
        checksum += buffer[0];
    }
    sequential_s = seconds_now() - start;

    srand(2026U);
    start = seconds_now();
    for (i = 0; i < random_reads; ++i) {
        uint64_t max_offset = file_size - block_size;
        uint64_t offset = max_offset == 0 ? 0 :
            ((uint64_t)(unsigned int)rand() * (uint64_t)(unsigned int)rand()) % max_offset;
        offset -= offset % block_size;
        if (seek_to(file, offset) != 0 || fread(buffer, 1, (size_t)block_size, file) != (size_t)block_size) {
            fprintf(stderr, "Error en lectura aleatoria.\n");
            fclose(file); remove(file_name); free(buffer); return EXIT_FAILURE;
        }
        checksum += buffer[0];
    }
    random_s = seconds_now() - start;

    if (fclose(file) != 0) {
        fprintf(stderr, "No se pudo cerrar %s.\n", file_name);
        remove(file_name); free(buffer); return EXIT_FAILURE;
    }
    file = NULL;
    start = seconds_now();
    if (remove(file_name) != 0) {
        fprintf(stderr, "No se pudo eliminar %s: %s\n", file_name, strerror(errno));
        free(buffer); return EXIT_FAILURE;
    }
    delete_s = seconds_now() - start;

    csv = fopen(csv_name, "a+");
    if (csv == NULL) {
        fprintf(stderr, "No se pudo abrir %s: %s\n", csv_name, strerror(errno));
        free(buffer); return EXIT_FAILURE;
    }
    fseek(csv, 0, SEEK_END);
    if (ftell(csv) == 0) {
        fprintf(csv, "archivo,tamano_mib,bloque_kib,lecturas_aleatorias,creacion_s,"
                    "lectura_secuencial_s,lectura_aleatoria_s,eliminacion_s,checksum\n");
    }
    fprintf(csv, "%s,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%.6f,%.6f,%.6f,%.6f,%" PRIu64 "\n",
            file_name, size_mb, block_kb, random_reads, create_s, sequential_s, random_s, delete_s, checksum);
    fclose(csv);
    free(buffer);
    printf("Creacion: %.6f s\nLectura secuencial: %.6f s\nLectura aleatoria: %.6f s\n"
           "Eliminacion: %.6f s\nChecksum: %" PRIu64 "\nCSV: %s\n",
           create_s, sequential_s, random_s, delete_s, checksum, csv_name);
    return EXIT_SUCCESS;
}
