#ifndef WARC_STREAM_WARC_FILE_HPP
#define WARC_STREAM_WARC_FILE_HPP

#include "warc/warc.hpp"

#include <string>

namespace warc {

// Reads a local file in fixed-size chunks. The parser never loads the whole
// file, and payload bytes are forwarded through the supplied Events callbacks.
FinishResult parse_file(const std::string& path,
                        Events events = {},
                        Options options = {},
                        std::size_t read_buffer_bytes = 64U * 1024U);

}  // namespace warc

#endif
