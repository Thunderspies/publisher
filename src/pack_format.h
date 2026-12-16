#ifndef PUBLISHER_PACK_FORMAT_H
#define PUBLISHER_PACK_FORMAT_H

#include <publisher/publisher.h>

inline constexpr char px_managed_marker_path[] = ".publisher/packed";
inline constexpr char px_managed_marker[] = "publisher.packed/1\n";
inline constexpr char px_catalog_path[] = "catalog.bin";
inline constexpr size_t px_catalog_limit = 128u * 1024u * 1024u;

publisher_status px_pack_managed(const char *root, bool *out,
	publisher_error *error);

#endif
