#include "udf_archive/udf_archive.hpp"

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>

using namespace udf_archive;

namespace {

const char* mapKindName(PartitionMapKind kind) {
  switch (kind) {
    case PartitionMapKind::Type1Physical:
      return "Type1-physical";
    case PartitionMapKind::Type2Virtual:
      return "Type2-virtual-VAT";
    case PartitionMapKind::Type2Sparable:
      return "Type2-sparable";
    case PartitionMapKind::Type2Metadata:
      return "Type2-metadata";
    case PartitionMapKind::Unknown:
      return "unknown";
  }
  return "unknown";
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: udf_inspect <udf-image>\n";
    return 2;
  }

  try {
    auto image = std::make_shared<FileImage>(std::string(argv[1]));
    UdfReader reader(image);
    const VolumeLayout& layout = reader.parseVolume();

    std::cout << "sector_size=" << layout.sector_size << '\n';
    std::cout << "anchor_lbn=" << layout.anchor.candidate_lbn
              << " main_vds_lbn=" << layout.main_vds_lbn
              << " main_vds_length=" << layout.main_vds_length << '\n';

    for (const PrimaryVolumeDescriptor& pvd : layout.primary_descriptors) {
      std::cout << "PVD lbn=" << pvd.location_lbn
                << " sequence=" << pvd.sequence_number
                << " volume=" << pvd.volume_identifier << '\n';
    }

    for (const PartitionDescriptor& partition : layout.partitions) {
      std::cout << "Partition lbn=" << partition.location_lbn
                << " number=" << partition.number
                << " start=" << partition.start_lbn
                << " length=" << partition.length_lbns
                << " contents=" << partition.contents.identifierText() << '\n';
    }

    for (const LogicalVolumeDescriptor& volume : layout.logical_volumes) {
      std::cout << "LVD lbn=" << volume.location_lbn
                << " block_size=" << volume.logical_block_size
                << " volume=" << volume.volume_identifier
                << " maps=" << volume.maps.size() << '\n';
      for (const PartitionMap& map : volume.maps) {
        std::cout << "  map type=" << static_cast<unsigned>(map.map_type)
                  << " length=" << static_cast<unsigned>(map.map_length)
                  << " kind=" << mapKindName(map.kind)
                  << " partition=" << map.partition_number
                  << " identifier=" << map.partition_identifier.identifierText();
        if (map.kind == PartitionMapKind::Type2Sparable) {
          std::cout << " packet_length=" << map.packet_length
                    << " tables=" << static_cast<unsigned>(map.sparing_table_count);
          for (uint8_t index = 0; index < map.sparing_table_count; ++index) {
            std::cout << " table_location[" << static_cast<unsigned>(index)
                      << "]=" << map.sparing_table_locations[index];
          }
        }
        std::cout << '\n';
      }
    }

    if (reader.findMap(PartitionMapKind::Type2Virtual) != nullptr) {
      try {
        const VatMapping vat = reader.findLatestVat();
        std::cout << "VAT icb_lbn=" << vat.header().icb_lbn
                  << " entries=" << vat.size()
                  << " header_length=" << vat.header().header_length
                  << " previous=" << vat.header().previous_vat << '\n';
        const std::size_t shown = vat.size() < 8U ? vat.size() : 8U;
        for (std::size_t index = 0; index < shown; ++index) {
          std::cout << "  vat[" << index << "] raw=" << vat.rawEntry(index)
                    << " physical=" << vat.resolve(index) << '\n';
        }
      } catch (const UdfError& error) {
        std::cerr << "VAT scan failed: " << error.what() << '\n';
      }
    }

    const PartitionMap* sparable = reader.findMap(PartitionMapKind::Type2Sparable);
    if (sparable != nullptr) {
      const std::vector<SparingTableInfo> tables = reader.loadSparingTables(*sparable);
      for (const SparingTableInfo& table : tables) {
        std::cout << "SparingTable lbn=" << table.location_lbn
                  << " valid=" << (table.valid ? 1 : 0)
                  << " entries=" << table.entries.size();
        if (!table.valid) {
          std::cout << " error=" << table.error;
        }
        std::cout << '\n';
        for (const SparingEntry& entry : table.entries) {
          std::cout << "  " << entry.original_location << " -> "
                    << entry.mapped_location << '\n';
        }
      }
    }

    return 0;
  } catch (const UdfError& error) {
    std::cerr << "UDF error [" << static_cast<int>(error.code()) << "]: "
              << error.what() << '\n';
    return 1;
  } catch (const std::exception& error) {
    std::cerr << "error: " << error.what() << '\n';
    return 1;
  }
}
