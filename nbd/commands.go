package nbd

import "context"

// ReadAt issues NBD_CMD_READ and returns exactly len(dst) bytes. With
// structured replies negotiated, OFFSET_DATA/OFFSET_HOLE fragments may arrive
// interleaved with other requests and are validated for full coverage.
func (c *Conn) ReadAt(ctx context.Context, dst []byte, offset uint64) error {
	length := uint64(len(dst))
	if err := validateRange(offset, length); err != nil {
		return err
	}
	if length == 0 {
		return nil
	}
	in, err := c.issue(ctx, CmdRead, 0, offset, uint32(length), nil, dst)
	if err != nil {
		return err
	}
	return in.wait(ctx)
}

// WriteAt issues NBD_CMD_WRITE carrying p.
func (c *Conn) WriteAt(ctx context.Context, p []byte, offset uint64) error {
	return c.write(ctx, p, offset, 0)
}

// WriteAtFUA issues NBD_CMD_WRITE with NBD_CMD_FLAG_FUA (forced unit access).
func (c *Conn) WriteAtFUA(ctx context.Context, p []byte, offset uint64) error {
	return c.write(ctx, p, offset, CmdFlagFUA)
}

func (c *Conn) write(ctx context.Context, p []byte, offset uint64, flags uint16) error {
	length := uint64(len(p))
	if err := validateRange(offset, length); err != nil {
		return err
	}
	if length == 0 {
		return nil
	}
	in, err := c.issue(ctx, CmdWrite, flags, offset, uint32(length), p, nil)
	if err != nil {
		return err
	}
	return in.wait(ctx)
}

// Flush issues NBD_CMD_FLUSH.
func (c *Conn) Flush(ctx context.Context) error {
	in, err := c.issue(ctx, CmdFlush, 0, 0, 0, nil, nil)
	if err != nil {
		return err
	}
	return in.wait(ctx)
}

// Discard issues NBD_CMD_DISCARD (trim) for [offset, offset+length).
func (c *Conn) Discard(ctx context.Context, offset uint64, length uint64) error {
	if err := validateRange(offset, length); err != nil {
		return err
	}
	if length == 0 {
		return nil
	}
	in, err := c.issue(ctx, CmdDiscard, 0, offset, uint32(length), nil, nil)
	if err != nil {
		return err
	}
	return in.wait(ctx)
}

// WriteZeroes issues NBD_CMD_WRITE_ZEROES over [offset, offset+length).
// noHole sets NBD_CMD_FLAG_NO_HOLE so the server must physically write zeroes
// rather than merely punching a sparse hole; fua sets NBD_CMD_FLAG_FUA.
func (c *Conn) WriteZeroes(ctx context.Context, offset uint64, length uint64, noHole, fua bool) error {
	if err := validateRange(offset, length); err != nil {
		return err
	}
	if length == 0 {
		return nil
	}
	var flags uint16
	if noHole {
		flags |= CmdFlagNoHole
	}
	if fua {
		flags |= CmdFlagFUA
	}
	in, err := c.issue(ctx, CmdWriteZeroes, flags, offset, uint32(length), nil, nil)
	if err != nil {
		return err
	}
	return in.wait(ctx)
}

// BlockStatusResult maps a negotiated metadata context id to its merged,
// request-aligned extent list.
type BlockStatusResult map[uint32][]Extent

// Contexts returns the context ids present in the result.
func (b BlockStatusResult) Contexts() []uint32 {
	ids := make([]uint32, 0, len(b))
	for id := range b {
		ids = append(ids, id)
	}
	return ids
}

// BlockStatus issues NBD_CMD_BLOCK_STATUS. The extents returned for every
// context start at offset, never overlap and total exactly length bytes.
func (c *Conn) BlockStatus(ctx context.Context, offset uint64, length uint64) (BlockStatusResult, error) {
	if err := validateRange(offset, length); err != nil {
		return nil, err
	}
	if length == 0 {
		return BlockStatusResult{}, nil
	}
	in, err := c.issue(ctx, CmdBlockStatus, 0, offset, uint32(length), nil, nil)
	if err != nil {
		return nil, err
	}
	if err := in.wait(ctx); err != nil {
		return nil, err
	}
	return BlockStatusResult(in.bsResult), nil
}
