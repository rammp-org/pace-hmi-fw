#pragma once

/**
 * @file storage.hpp
 * @brief Files on the `storage` partition: espp::FileSystem (LittleFS),
 *        mounted at /storage. First use mounts it, formatting a blank one.
 */

#include <string>
#include <string_view>

/// Full path of `name` in the storage root.
std::string storage_path(std::string_view name);

/// Replace a file's contents. Written aside and renamed over the old one
/// (LittleFS renames atomically), so a reset mid-write leaves the previous
/// file, never half of one. Logs and returns false on failure.
bool storage_write(std::string_view name, std::string_view contents);

/// Copies the files of the `storage` partition from before the two-slot layout
/// (partitions.csv), which now lies inside ota_1, into the new one. Call before the first
/// read. Does nothing once the new partition has files, or once an update has been
/// written to ota_1.
void storage_migrate_legacy();
