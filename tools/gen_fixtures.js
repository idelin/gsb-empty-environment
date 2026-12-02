#!/usr/bin/env node
// Generate binary SWF/ABC fixtures for the swf_abc_audit CLI checks.
// Zero dependencies (Node.js standard library only).  Mirrors
// tools/gen_fixtures.py and the in-memory builders in tests/test_abc_audit.cpp.
//
// Usage: node tools/gen_fixtures.js [output_dir]

"use strict";

const fs = require("fs");
const path = require("path");

const OP_GETLOCAL = 0x62;
const OP_SETLOCAL = 0x63;
const OP_PUSHBYTE = 0x24;
const OP_ADD = 0xA0;
const OP_POP = 0x29;
const OP_RETURNVOID = 0x47;
const OP_JUMP = 0x10;
const OP_IFTRUE = 0x11;
const OP_PUSHNULL = 0x20;
const TAG_DOABC = 82;
const MN_QNAME = 0x07;
const NS_NAMESPACE = 0x01;

class ByteBuilder {
    constructor() {
        this.chunks = [];
        this.length = 0;
    }
    _push(bytes) {
        const buf = Buffer.from(bytes);
        this.chunks.push(buf);
        this.length += buf.length;
    }
    u8(value) { this._push([value & 0xff]); }
    u16(value) {
        const buf = Buffer.alloc(2);
        buf.writeUInt16LE(value & 0xffff, 0);
        this._push(buf);
    }
    u32(value) {
        const buf = Buffer.alloc(4);
        buf.writeUInt32LE(value >>> 0, 0);
        this._push(buf);
    }
    leb(value) {
        let v = value >>> 0;
        const out = [];
        while (true) {
            let byte = v & 0x7f;
            v >>>= 7;
            if (v !== 0) byte |= 0x80;
            out.push(byte);
            if (v === 0) break;
        }
        this._push(out);
    }
    raw(data) { this._push(data); }
    text(value) { this._push(Buffer.from(value, "utf8")); }
    bytes(data) { this._push(data); }
    patchU32(offset, value) {
        const merged = this.get();
        merged.writeUInt32LE(value >>> 0, offset);
        this.chunks = [merged];
    }
    get() { return Buffer.concat(this.chunks, this.length); }
}

function buildOneBodyAbc(code, opts = {}) {
    const maxStack = opts.maxStack ?? 4;
    const localCount = opts.localCount ?? 4;
    const initScope = opts.initScope ?? 0;
    const maxScope = opts.maxScope ?? 8;
    const exceptions = opts.exceptions ?? [];
    const a = new ByteBuilder();
    a.u16(16);
    a.u16(46);
    a.leb(0);          // int_count
    a.leb(0);          // uint_count
    a.leb(0);          // double_count
    a.leb(1);          // string_count
    a.leb(0);          // string[1] length 0
    a.leb(0);          // namespace_count
    a.leb(0);          // ns_set_count
    a.leb(0);          // multiname_count
    a.leb(1);          // method_count
    a.leb(0);          // param_count
    a.leb(0);          // return_type void
    a.leb(1);          // method name -> string[1]
    a.u8(0);           // flags
    a.leb(0);          // metadata_count
    a.leb(0);          // class_count
    a.leb(0);          // script_count
    a.leb(1);          // body_count
    a.leb(0);          // method index
    a.leb(maxStack);
    a.leb(localCount);
    a.leb(initScope);
    a.leb(maxScope);
    a.leb(code.length);
    a.bytes(code);
    a.leb(exceptions.length);
    for (const ex of exceptions) {
        a.leb(ex[0]);
        a.leb(ex[1]);
        a.leb(ex[2]);
        a.leb(ex[3]);
        a.leb(ex[4]);
    }
    a.leb(0);          // body trait_count
    return a.get();
}

function wrapSwf(abc, name = "test") {
    const tag = new ByteBuilder();
    tag.u32(0);
    tag.text(name);
    tag.u8(0);
    tag.bytes(abc);

    const swf = new ByteBuilder();
    swf.u8(0x46); // F
    swf.u8(0x57); // W
    swf.u8(0x53); // S
    swf.u8(10);
    const lengthOffset = swf.length;
    swf.u32(0);
    swf.u8(0x00); // RECT Nbits=0
    const tagBytes = tag.get();
    if (tagBytes.length < 0x3f) {
        swf.u16((TAG_DOABC << 6) | tagBytes.length);
    } else {
        swf.u16((TAG_DOABC << 6) | 0x3f);
        swf.u32(tagBytes.length);
    }
    swf.bytes(tagBytes);
    swf.u16(0); // End
    const out = swf.get();
    out.writeUInt32LE(out.length, lengthOffset);
    return out;
}

function main() {
    const outDir = path.resolve(process.argv[2] ||
        path.join(__dirname, "..", "tests", "fixtures"));
    fs.mkdirSync(outDir, { recursive: true });
    const manifest = [];

    function emit(filename, mode, data, expectedRc, expectedCode = "") {
        fs.writeFileSync(path.join(outDir, filename), data);
        console.log(`wrote ${filename} (${data.length} bytes)`);
        manifest.push([filename, mode, expectedRc, expectedCode]);
    }

    const legalCode = Buffer.from([
        OP_GETLOCAL, 0x00,
        OP_PUSHBYTE, 0x01,
        OP_ADD,
        OP_SETLOCAL, 0x00,
        OP_RETURNVOID,
    ]);
    const legalAbc = buildOneBodyAbc(legalCode);
    emit("legal_method.abc", "abc", legalAbc, 0);
    emit("legal_method.swf", "swf", wrapSwf(legalAbc, "legal"), 0);

    const cfgCode = Buffer.from([
        OP_PUSHNULL,
        OP_IFTRUE, 0x0a, 0x00, 0x00,
        OP_PUSHBYTE, 0x01,
        OP_JUMP, 0x06, 0x00, 0x00,
        OP_PUSHBYTE, 0x02,
        OP_POP,
        OP_RETURNVOID,
    ]);
    const cfgAbc = buildOneBodyAbc(cfgCode, {
        maxStack: 4, localCount: 1,
        exceptions: [[0, cfgCode.length, 13, 0, 0]],
    });
    emit("legal_cfg.swf", "swf", wrapSwf(cfgAbc, "cfg"), 0);

    const badLeb = new ByteBuilder();
    badLeb.u16(16);
    badLeb.u16(46);
    badLeb.raw([0x80, 0x80, 0x80, 0x80, 0x80, 0x00]);
    const badLebBytes = badLeb.get();
    emit("bad_leb6_u30.abc", "abc", badLebBytes, 1, "LEB128_TOO_MANY_BYTES");
    emit("bad_leb6_u30.swf", "swf", wrapSwf(badLebBytes, "badleb"), 1,
        "LEB128_TOO_MANY_BYTES");

    const badMn = new ByteBuilder();
    badMn.u16(16); badMn.u16(46);
    badMn.leb(0); badMn.leb(0); badMn.leb(0);
    badMn.leb(1);
    badMn.leb(1); badMn.u8(0x78); // "x"
    badMn.leb(0); // namespaces
    badMn.leb(0); // ns sets
    badMn.leb(1); // multinames
    badMn.u8(MN_QNAME);
    badMn.leb(0); // ns
    badMn.leb(99); // name OOB
    for (let i = 0; i < 5; ++i) badMn.leb(0);
    emit("bad_multiname.swf", "swf", wrapSwf(badMn.get(), "mn"), 1,
        "MULTINAME_REF_OUT_OF_RANGE");

    const midCode = Buffer.from([
        OP_JUMP, 0x05, 0x00, 0x00,
        OP_PUSHBYTE, 0x01,
        OP_RETURNVOID,
    ]);
    emit("bad_branch_middle.swf", "swf",
        wrapSwf(buildOneBodyAbc(midCode), "mid"), 1,
        "BRANCH_TARGET_NOT_INSTRUCTION_START");

    const underCode = Buffer.from([OP_POP, OP_RETURNVOID]);
    emit("bad_stack_underflow.swf", "swf",
        wrapSwf(buildOneBodyAbc(underCode, { maxStack: 2, localCount: 1 }),
                "underflow"), 1, "STACK_UNDERFLOW");

    const cycle = new ByteBuilder();
    cycle.u16(16); cycle.u16(46);
    cycle.leb(0); cycle.leb(0); cycle.leb(0);
    cycle.leb(3);
    cycle.leb(1); cycle.u8(0x41); // "A"
    cycle.leb(2); cycle.text("ns");
    cycle.leb(1); cycle.u8(0x42); // "B"
    cycle.leb(1);
    cycle.u8(NS_NAMESPACE); cycle.leb(2);
    cycle.leb(0);
    cycle.leb(2);
    cycle.u8(MN_QNAME); cycle.leb(1); cycle.leb(1);
    cycle.u8(MN_QNAME); cycle.leb(1); cycle.leb(1);
    cycle.leb(1);
    cycle.leb(0); cycle.leb(0); cycle.leb(1); cycle.u8(0);
    cycle.leb(0);
    cycle.leb(1);
    cycle.leb(1); cycle.leb(2); cycle.u8(0);
    cycle.leb(0); cycle.leb(0); cycle.leb(0);
    cycle.leb(0); cycle.leb(0);
    cycle.leb(0);
    cycle.leb(0);
    emit("bad_super_cycle.swf", "swf", wrapSwf(cycle.get(), "cycle"), 1,
        "SUPER_CHAIN_CYCLE");

    const badRect = Buffer.from([
        0x46, 0x57, 0x53, 10, 0x09, 0x00, 0x00, 0x00, 0xff,
    ]);
    emit("bad_rect.swf", "swf", badRect, 1, "RECT_TRUNCATED");

    const tag = new ByteBuilder();
    tag.u16((1 << 6) | 100);
    tag.u8(0xaa);
    const tagSwf = new ByteBuilder();
    tagSwf.u8(0x46); tagSwf.u8(0x57); tagSwf.u8(0x53); tagSwf.u8(10);
    const lenOff = tagSwf.length;
    tagSwf.u32(0);
    tagSwf.u8(0x00);
    tagSwf.bytes(tag.get());
    tagSwf.u16(0);
    const tagOut = tagSwf.get();
    tagOut.writeUInt32LE(tagOut.length, lenOff);
    emit("bad_tag_truncated.swf", "swf", tagOut, 1, "TAG_BODY_TRUNCATED");

    const manifestPath = path.join(outDir, "manifest.tsv");
    const lines = ["filename\tmode\texpected_rc\texpected_code"];
    for (const row of manifest) lines.push(row.join("\t"));
    fs.writeFileSync(manifestPath, lines.join("\n") + "\n");
    console.log(`manifest: ${manifest.length} fixtures in ${outDir}`);
}

main();
