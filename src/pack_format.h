#ifndef PUBLISHER_PACK_FORMAT_H
#define PUBLISHER_PACK_FORMAT_H

#include <publisher/publisher.h>

inline constexpr char px_managed_marker_path[] = ".publisher/packed";
inline constexpr char px_managed_marker[] = "publisher.packed/1\n";

publisher_status px_pack_managed(const char *root, bool *out,
	publisher_error *error);

#endif
