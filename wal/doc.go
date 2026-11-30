// Package wal implements a zero-dependency SQLite-compatible write-ahead log.
//
// The package covers four parts of the official SQLite WAL file format:
//
//   - Binary codec for the 32-byte big-endian WAL header and the 24-byte
//     big-endian frame header, including the cumulative 64-bit checksum in
//     both little-endian (magic 0x377f0682) and big-endian (0x377f0683)
//     word orders. Each frame checksum starts from the previous frame's
//     (s0, s1) and covers the first 8 bytes of the frame header plus the
//     complete page payload.
//   - Crash recovery (Recover / RecoverFile): frames are validated from
//     frame 1 against the header salts and the running checksum; recovery
//     stops at the first salt mismatch or checksum break, discards every
//     frame after the last commit frame (the last non-zero dbSize), and
//     builds a pgno -> latestFrame index over the retained prefix.
//   - Multi-version read transactions (BeginRead): each snapshot locks the
//     current mxFrame in one of five aReadMark slots, reads only frames at
//     or below that boundary, and falls back to the main BlockStore on a
//     miss.
//   - Checkpointer with the four SQLite modes (PASSIVE, FULL, RESTART,
//     TRUNCATE). mxSafeFrame is the minimum boundary over all occupied read
//     slots; RESTART/TRUNCATE rotate salt1/salt2, reset the write cursor,
//     and TRUNCATE additionally cuts the WAL to zero bytes.
package wal
