#ifndef SPX_G2P_H
#define SPX_G2P_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Return NULL if the model is absent or invalid. */
void* g2p_load(const char* model_path);
void* g2p_load_with_dictionary(const char* model_path, const char* dictionary_path);
void g2p_free(void* model);
/* index is a zero-based Unicode code point, not a byte offset.
   Returns bytes needed including NUL, even if dst is too short, or -1 on error. */
int g2p_predict(void* model, const char* utf8, uint32_t index, char* dst, size_t capacity);

#ifdef __cplusplus
}
#endif
#endif
