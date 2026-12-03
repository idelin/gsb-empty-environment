#!/usr/bin/env bash
# Dev-only independent oracle for LoRaWAN MIC test vectors.
#
# It implements RFC 4493 AES-CMAC in bash on top of the system OpenSSL/LibreSSL
# AES-128-ECB primitive (a different AES implementation than the in-tree C++
# one). The script first self-checks the four published RFC 4493 vectors and
# then prints LoRaWAN 1.0/1.1 MIC and key-derivation vectors to hard-code in
# tests/test_crypto.cpp.
#
# This tool is NOT part of the delivered library; the library itself has no
# external dependencies.
set -u

aes_block() {  # $1=keyhex(32) $2=blockhex(32) -> ciphertext hex(32)
    local key="$1" block="$2"
    printf '%s' "$block" | xxd -r -p | openssl enc -aes-128-ecb -K "$key" -nopad 2>/dev/null \
        | xxd -p | tr -d ' \n'
}

hxor() {  # XOR two equal-length hex strings
    local a="$1" b="$2" out="" i x
    for ((i = 0; i < ${#a}; i += 2)); do
        x=$(( 16#${a:i:2} ^ 16#${b:i:2} ))
        out+=$(printf '%02x' "$x")
    done
    printf '%s' "$out"
}

lshift128() {  # left-shift a 16-byte hex block by one bit
    local a="$1" out=() carry=0 i byte next
    for ((i = 15; i >= 0; i--)); do
        byte=$((16#${a:i*2:2}))
        next=$(((byte >> 7) & 1))
        out[$i]=$(printf '%02x' "$((( (byte << 1) & 0xff) | carry ))")
        carry=$next
    done
    local r=""
    for ((i = 0; i < 16; i++)); do r+="${out[$i]}"; done
    printf '%s' "$r"
}

cmac() {  # $1=keyhex $2=messagehex -> CMAC hex (32)
    local key="$1" msg="$2"
    local zero="00000000000000000000000000000000"
    local L k1 k2
    L=$(aes_block "$key" "$zero")
    k1=$(lshift128 "$L")
    if [ $((16#${L:0:2} & 0x80)) -ne 0 ]; then
        k1=$(hxor "$k1" "00000000000000000000000000000087")
    fi
    k2=$(lshift128 "$k1")
    if [ $((16#${k1:0:2} & 0x80)) -ne 0 ]; then
        k2=$(hxor "$k2" "00000000000000000000000000000087")
    fi

    local bytes=$(( ${#msg} / 2 ))
    local last blocks b cur inp X
    if [ "$bytes" -eq 0 ]; then
        last=$(hxor "80000000000000000000000000000000" "$k2")
        blocks=1
    elif [ $((bytes % 16)) -eq 0 ]; then
        blocks=$((bytes / 16))
        last=$(hxor "${msg:((blocks - 1) * 32):32}" "$k1")
    else
        local full=$((bytes / 16)) rem=$((bytes % 16)) padded
        blocks=$((full + 1))
        padded="${msg:full*32:rem*2}80"
        while [ ${#padded} -lt 32 ]; do padded+="00"; done
        last=$(hxor "$padded" "$k2")
    fi

    X="$zero"
    for ((b = 0; b < blocks; b++)); do
        if [ "$b" -eq $((blocks - 1)) ]; then
            cur="$last"
        else
            cur="${msg:b*32:32}"
        fi
        inp=$(hxor "$cur" "$X")
        X=$(aes_block "$key" "$inp")
    done
    printf '%s' "$X"
}

check() {
    local name="$1" got="$2" want="$3"
    if [ "$got" = "$want" ]; then
        echo "RFC-OK   $name $got"
    else
        echo "RFC-FAIL $name got=$got want=$want"
        exit 1
    fi
}

K="2b7e151628aed2a6abf7158809cf4f3c"
M16="6bc1bee22e409f96e93d7e117393172a"
M40="6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411"
M64="6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710"

check "cmac-empty" "$(cmac "$K" "")" "bb1d6929e95937287fa37d129b756746"
check "cmac-16"    "$(cmac "$K" "$M16")" "070a16b46b4d4144f79bdd9dd04a287c"
# The len=40/64 constants below are the published RFC 4493 / draft-songlee
# values (the frequently mis-quoted ...e531... variant is a different set).
check "cmac-40"    "$(cmac "$K" "$M40")" "dfa66747de9ae63030ca32611497c827"
check "cmac-64"    "$(cmac "$K" "$M64")" "51f0bebf7e3b9d92fc49741779363cfe"

echo
echo "=== LoRaWAN vectors ==="

KF="2b7e151628aed2a6abf7158809cf4f3c"   # FNwkSIntKey (RFC key for readability)
KS="000102030405060708090a0b0c0d0e0f"   # SNwkSIntKey

# Uplink message: MHDR=0x40(UnconfirmedDataUp), DevAddr=0x01020304 LE,
# FCtrl=0x00, FCnt16=5 LE, FPort=1, FRMPayload="Hello".
MSG="40040302010005000148656c6c6f"

# B0: 49 | Dir=00 | 00 | DevAddr(04030201) | FCnt32=5(05000000) | 00 | len=14(0e00) | 0000
B0="4900000403020105000000000e000000"
# B1: 49 | ConfFCnt=0000 | 00 | TxDr=05 | TxCh=03 | Dir=00 | 00 | DevAddr(04030201) | FCntUp=5(05000000)
B1="49000000050300000403020105000000"

CMAC_F=$(cmac "$KF" "${B0}${MSG}")
CMAC_S=$(cmac "$KS" "${B1}${MSG}")
echo "MSG=$MSG"
echo "B0=$B0"
echo "B1=$B1"
echo "CMAC_F(FNwkSIntKey,B0|msg)=$CMAC_F"
echo "CMAC_S(SNwkSIntKey,B1|msg)=$CMAC_S"
echo "LEGACY_MIC_B0_KF=${CMAC_F:0:8}"
echo "DUAL_MIC_11=${CMAC_S:0:4}${CMAC_F:0:4}"

# Key derivation 1.1 vector (AES-128-ECB of the 16-byte derivation block).
NWK="000102030405060708090a0b0c0d0e0f"
DERIVE_BLOCK="01563412112233445566778802010000"
echo "DERIVE_FNWK_LABEL01_BLOCK=$DERIVE_BLOCK"
echo "DERIVE_FNWK_KEY=$(aes_block "$NWK" "$DERIVE_BLOCK")"

# Join-style CMAC vector (JoinAccept message with JSIntKey=KS).
# 1.1 JoinAccept plaintext-ish message: MHDR=0x20 (JoinAccept MType=1 <<5 = 0x20),
# body: JoinNonce=0x112233 (wire 33 22 11), JoinEUI=1122334455667788,
# DevAddr=0x0a0b0c0d LE=0d0c0b0a, DLSettings=0x00, RxDelay=0x01.
JACC="2033221111223344556677880d0c0b0a0001"
echo "JOINACCEPT_MSG=$JACC (len=$(( ${#JACC} / 2 )))"
echo "JOINACCEPT_MIC_JSINT=$(cmac "$KS" "$JACC" | cut -c1-8)"
