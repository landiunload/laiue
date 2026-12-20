#pragma once

#include "content/content_catalog.h"

#define LAIUE_CONTENT_LOADER_MAX_CAPACITY 1024u

#define LAIUE_CONTENT_LOAD_OK 0u
#define LAIUE_CONTENT_LOAD_PENDING 1u
#define LAIUE_CONTENT_LOAD_INVALID 2u
#define LAIUE_CONTENT_LOAD_LIMIT 3u
#define LAIUE_CONTENT_LOAD_FULL 4u
#define LAIUE_CONTENT_LOAD_IO_ERROR 5u
#define LAIUE_CONTENT_LOAD_OUT_OF_MEMORY 6u

typedef struct LaiueContentLoader LaiueContentLoader;

/* A single background reader. Copies the catalog root at creation. Capacity
 * bounds live tickets, including completed ones. byteBudget bounds file data,
 * excluding paths and bookkeeping. Both limits must be positive. The caller
 * owns the content tree and must keep parent directories stable during use.
 * The full path, including NUL, is limited to 1024 wchar_t elements. */
LAIUE_CONTENT_API LaiueContentLoader *LaiueContentLoaderCreate(LaiueContentCatalog *catalog,
                                                               uint32_t capacity,
                                                               uint64_t byteBudget);

/* Stop all callers and users of borrowed bytes first. Drops queued work
 * and joins the reader. A synchronous OS read in progress can delay this. */
LAIUE_CONTENT_API void LaiueContentLoaderDestroy(LaiueContentLoader *loader);

/* Thread-safe. For a single file, pass its catalog name and NULL resourcePath.
 * For a directory pack, include the extension in the relative resource path.
 * Higher priority goes first, FIFO for ties. Exact path matches share one
 * read and result while held. The highest live priority wins before dispatch.
 * On success the caller owns one ticket scoped to this loader. */
LAIUE_CONTENT_API uint32_t LaiueContentLoaderRequest(LaiueContentLoader *loader, uint32_t type,
                                                     const wchar_t *packName,
                                                     const wchar_t *resourcePath, uint32_t priority,
                                                     uint64_t *ticket);

/* Poll never waits for I/O. Successful bytes remain valid until this ticket
 * is released, with NULL and zero for an empty file. Errors, including a
 * file exceeding the remaining budget, are terminal for this ticket. */
LAIUE_CONTENT_API uint32_t LaiueContentLoaderPoll(LaiueContentLoader *loader, uint64_t ticket,
                                                  const uint8_t **bytes, uint64_t *size);

/* Cancels this interest, including a pending request. The last release drops
 * the shared result. Stop using the borrowed bytes before calling Release. */
LAIUE_CONTENT_API uint32_t LaiueContentLoaderRelease(LaiueContentLoader *loader, uint64_t ticket);
