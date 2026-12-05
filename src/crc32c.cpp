#include "gsb/crc32c.hpp"

namespace gsb {

namespace {

const uint32_t kPolynomialReflected = 0x82F63B78u;

uint32_t crcTableEntry(uint32_t index) {
    uint32_t crc = index;
    for (int bit = 0; bit < 8; ++bit) {
        crc = (crc >> 1) ^
              (kPolynomialReflected & static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u)));
    }
    return crc;
}

const uint32_t* crcTable() {
    static const uint32_t table[256] = {
        crcTableEntry(0),   crcTableEntry(1),   crcTableEntry(2),   crcTableEntry(3),
        crcTableEntry(4),   crcTableEntry(5),   crcTableEntry(6),   crcTableEntry(7),
        crcTableEntry(8),   crcTableEntry(9),   crcTableEntry(10),  crcTableEntry(11),
        crcTableEntry(12),  crcTableEntry(13),  crcTableEntry(14),  crcTableEntry(15),
        crcTableEntry(16),  crcTableEntry(17),  crcTableEntry(18),  crcTableEntry(19),
        crcTableEntry(20),  crcTableEntry(21),  crcTableEntry(22),  crcTableEntry(23),
        crcTableEntry(24),  crcTableEntry(25),  crcTableEntry(26),  crcTableEntry(27),
        crcTableEntry(28),  crcTableEntry(29),  crcTableEntry(30),  crcTableEntry(31),
        crcTableEntry(32),  crcTableEntry(33),  crcTableEntry(34),  crcTableEntry(35),
        crcTableEntry(36),  crcTableEntry(37),  crcTableEntry(38),  crcTableEntry(39),
        crcTableEntry(40),  crcTableEntry(41),  crcTableEntry(42),  crcTableEntry(43),
        crcTableEntry(44),  crcTableEntry(45),  crcTableEntry(46),  crcTableEntry(47),
        crcTableEntry(48),  crcTableEntry(49),  crcTableEntry(50),  crcTableEntry(51),
        crcTableEntry(52),  crcTableEntry(53),  crcTableEntry(54),  crcTableEntry(55),
        crcTableEntry(56),  crcTableEntry(57),  crcTableEntry(58),  crcTableEntry(59),
        crcTableEntry(60),  crcTableEntry(61),  crcTableEntry(62),  crcTableEntry(63),
        crcTableEntry(64),  crcTableEntry(65),  crcTableEntry(66),  crcTableEntry(67),
        crcTableEntry(68),  crcTableEntry(69),  crcTableEntry(70),  crcTableEntry(71),
        crcTableEntry(72),  crcTableEntry(73),  crcTableEntry(74),  crcTableEntry(75),
        crcTableEntry(76),  crcTableEntry(77),  crcTableEntry(78),  crcTableEntry(79),
        crcTableEntry(80),  crcTableEntry(81),  crcTableEntry(82),  crcTableEntry(83),
        crcTableEntry(84),  crcTableEntry(85),  crcTableEntry(86),  crcTableEntry(87),
        crcTableEntry(88),  crcTableEntry(89),  crcTableEntry(90),  crcTableEntry(91),
        crcTableEntry(92),  crcTableEntry(93),  crcTableEntry(94),  crcTableEntry(95),
        crcTableEntry(96),  crcTableEntry(97),  crcTableEntry(98),  crcTableEntry(99),
        crcTableEntry(100), crcTableEntry(101), crcTableEntry(102), crcTableEntry(103),
        crcTableEntry(104), crcTableEntry(105), crcTableEntry(106), crcTableEntry(107),
        crcTableEntry(108), crcTableEntry(109), crcTableEntry(110), crcTableEntry(111),
        crcTableEntry(112), crcTableEntry(113), crcTableEntry(114), crcTableEntry(115),
        crcTableEntry(116), crcTableEntry(117), crcTableEntry(118), crcTableEntry(119),
        crcTableEntry(120), crcTableEntry(121), crcTableEntry(122), crcTableEntry(123),
        crcTableEntry(124), crcTableEntry(125), crcTableEntry(126), crcTableEntry(127),
        crcTableEntry(128), crcTableEntry(129), crcTableEntry(130), crcTableEntry(131),
        crcTableEntry(132), crcTableEntry(133), crcTableEntry(134), crcTableEntry(135),
        crcTableEntry(136), crcTableEntry(137), crcTableEntry(138), crcTableEntry(139),
        crcTableEntry(140), crcTableEntry(141), crcTableEntry(142), crcTableEntry(143),
        crcTableEntry(144), crcTableEntry(145), crcTableEntry(146), crcTableEntry(147),
        crcTableEntry(148), crcTableEntry(149), crcTableEntry(150), crcTableEntry(151),
        crcTableEntry(152), crcTableEntry(153), crcTableEntry(154), crcTableEntry(155),
        crcTableEntry(156), crcTableEntry(157), crcTableEntry(158), crcTableEntry(159),
        crcTableEntry(160), crcTableEntry(161), crcTableEntry(162), crcTableEntry(163),
        crcTableEntry(164), crcTableEntry(165), crcTableEntry(166), crcTableEntry(167),
        crcTableEntry(168), crcTableEntry(169), crcTableEntry(170), crcTableEntry(171),
        crcTableEntry(172), crcTableEntry(173), crcTableEntry(174), crcTableEntry(175),
        crcTableEntry(176), crcTableEntry(177), crcTableEntry(178), crcTableEntry(179),
        crcTableEntry(180), crcTableEntry(181), crcTableEntry(182), crcTableEntry(183),
        crcTableEntry(184), crcTableEntry(185), crcTableEntry(186), crcTableEntry(187),
        crcTableEntry(188), crcTableEntry(189), crcTableEntry(190), crcTableEntry(191),
        crcTableEntry(192), crcTableEntry(193), crcTableEntry(194), crcTableEntry(195),
        crcTableEntry(196), crcTableEntry(197), crcTableEntry(198), crcTableEntry(199),
        crcTableEntry(200), crcTableEntry(201), crcTableEntry(202), crcTableEntry(203),
        crcTableEntry(204), crcTableEntry(205), crcTableEntry(206), crcTableEntry(207),
        crcTableEntry(208), crcTableEntry(209), crcTableEntry(210), crcTableEntry(211),
        crcTableEntry(212), crcTableEntry(213), crcTableEntry(214), crcTableEntry(215),
        crcTableEntry(216), crcTableEntry(217), crcTableEntry(218), crcTableEntry(219),
        crcTableEntry(220), crcTableEntry(221), crcTableEntry(222), crcTableEntry(223),
        crcTableEntry(224), crcTableEntry(225), crcTableEntry(226), crcTableEntry(227),
        crcTableEntry(228), crcTableEntry(229), crcTableEntry(230), crcTableEntry(231),
        crcTableEntry(232), crcTableEntry(233), crcTableEntry(234), crcTableEntry(235),
        crcTableEntry(236), crcTableEntry(237), crcTableEntry(238), crcTableEntry(239),
        crcTableEntry(240), crcTableEntry(241), crcTableEntry(242), crcTableEntry(243),
        crcTableEntry(244), crcTableEntry(245), crcTableEntry(246), crcTableEntry(247),
        crcTableEntry(248), crcTableEntry(249), crcTableEntry(250), crcTableEntry(251),
        crcTableEntry(252), crcTableEntry(253), crcTableEntry(254), crcTableEntry(255)};
    return table;
}

} // namespace

void Crc32C::update(const uint8_t* data, std::size_t length) {
    if (data == nullptr) return;
    const uint32_t* table = crcTable();
    for (std::size_t i = 0; i < length; ++i) {
        crc_ = (crc_ >> 8) ^ table[(crc_ ^ data[i]) & 0xFFu];
    }
}

uint32_t crc32c(const uint8_t* data, std::size_t length) {
    Crc32C crc;
    crc.update(data, length);
    return crc.finalize();
}

} // namespace gsb
