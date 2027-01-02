// SPDX-License-Identifier: MIT
// Pixel art drawn for Hardware Check. Coordinates are logical pixels.
const ink = '#191821',
  paper = '#fffef8',
  hot = '#d94043',
  blue = '#3963c8',
  sky = '#9dd6ff',
  mint = '#48af7b',
  gold = '#ffc75a',
  slate = '#86869b'
const R = (x, y, w, h, c = ink) =>
  '<rect x="' + x + '" y="' + y + '" width="' + w + '" height="' + h + '" fill="' + c + '"/>'
const P = (d, c = ink) => '<path fill="' + c + '" d="' + d + '"/>'
const svg = (size, body, n = size) =>
  '<svg aria-hidden="true" width="' +
  n +
  '" height="' +
  n +
  '" viewBox="0 0 ' +
  size +
  ' ' +
  size +
  '" shape-rendering="crispEdges" xmlns="http://www.w3.org/2000/svg">' +
  body +
  '</svg>'
const stripes = (x, y, w, h) =>
  ['#50b557', '#ffcf4c', '#ff872a', '#e84147', '#a345be', '#2384eb']
    .map((c, i) => R(x, y + i * h, w, h, c))
    .join('')
const disk =
  P('M1 1h12v1h1v1h1v12H1z') +
  P('M2 2h10v1h1v1h1v10H2z', blue) +
  R(4, 2, 7, 5) +
  R(5, 2, 5, 4, '#d5d4ce') +
  R(8, 2, 1, 3) +
  R(3, 8, 10, 6) +
  R(4, 9, 8, 5, paper) +
  R(5, 10, 6, 1, slate) +
  R(5, 12, 4, 1, slate)
const mac =
  R(3, 34, 34, 2, '#686882') +
  R(4, 36, 31, 1, '#76769a') +
  P('M6 3h25v1h1v2h1v23h-1v2h-1v4H5v-4H4V5h1V4h1z') +
  P('M6 5h1V4h23v1h1v2h1v21h-1v2H5V6h1z', '#e9e6d7') +
  R(6, 5, 24, 1, paper) +
  R(5, 6, 1, 22, paper) +
  R(30, 6, 2, 23, '#bbb6a9') +
  R(31, 8, 1, 20, '#8d8986') +
  R(6, 29, 24, 1, '#aaa599') +
  R(7, 7, 22, 15, '#7b7b79') +
  R(8, 8, 21, 14) +
  R(9, 9, 19, 12, '#34519a') +
  R(10, 10, 17, 10, '#8fd7fc') +
  R(11, 11, 15, 8, '#aee9ff') +
  R(12, 11, 4, 1, paper) +
  R(11, 12, 1, 2, paper) +
  R(15, 13, 2, 3) +
  R(21, 13, 2, 3) +
  R(16, 17, 1, 1) +
  R(21, 17, 1, 1) +
  R(17, 18, 4, 1) +
  R(7, 24, 4, 5, paper) +
  ['#44a053', '#fdbf3a', '#eb5738', '#9944ad', '#167ae3']
    .map((c, i) => R(7, 24 + i, 3, 1, c))
    .join('') +
  R(18, 25, 10, 2, '#fffef5') +
  R(18, 25, 10, 1) +
  R(26, 27, 2, 1, '#9f988c') +
  R(6, 31, 24, 3, '#bcb7a8') +
  R(8, 31, 20, 1, '#65605b') +
  R(7, 33, 21, 1, '#dfdbce') +
  P('M33 24h3v1h1v3h-1v-2h-1v-1h-2z') +
  P('M34 27h3v1h1v2h1v5h-1v1h-5v-1h-1v-6h1v-1h1z') +
  R(33, 30, 5, 5, '#dbd7c9') +
  R(34, 28, 2, 2, paper) +
  R(33, 31, 4, 1, '#ada99d') +
  R(37, 32, 1, 3, slate)
const graphic =
  R(0, 1, 2, 14) +
  R(1, 3, 14, 9) +
  R(2, 4, 12, 7, '#429262') +
  R(2, 4, 12, 1, '#83d79d') +
  R(4, 12, 8, 2) +
  R(5, 12, 6, 1, gold) +
  R(5, 5, 6, 6) +
  R(6, 6, 4, 4, '#758ea6') +
  R(7, 6, 2, 4) +
  R(6, 7, 4, 2) +
  R(7, 7, 2, 2, paper) +
  R(12, 6, 1, 3, gold) +
  R(0, 6, 2, 4, slate)
const socket =
  R(1, 2, 14, 12) +
  R(2, 3, 12, 10, '#9299a2') +
  R(2, 3, 11, 1, paper) +
  R(2, 4, 1, 8, '#e2e6ef') +
  R(3, 5, 10, 6) +
  R(6, 10, 4, 2) +
  [4, 6, 8, 10].map((x) => R(x, 5, 1, 3, gold)).join('') +
  R(3, 12, 2, 1, mint) +
  R(11, 12, 2, 1, gold)
const Icons = {
  logo: [
    20,
    P('M7 1h6v3h1v3h2v4h2v4h1v4h-6v-3H7v3H1v-4h1v-4h2V7h2V4h1z') +
      P('M8 2h4v3H8z', '#42b158') +
      R(7, 5, 6, 2, '#ffcf4b') +
      R(6, 7, 8, 3, '#ff912d') +
      R(5, 10, 10, 3, '#f04f4a') +
      R(3, 13, 14, 2, '#b24fbc') +
      R(2, 15, 4, 3, '#378bdf') +
      R(14, 15, 4, 3, '#378bdf') +
      P('M9 7h2v3h1v2H8v-2h1z'),
  ],
  mac: [40, mac],
  save: [16, disk],
  Graphics: [16, graphic],
  Network: [16, socket],
  wifi: [
    16,
    P('M4 2h8v1h2v1h2v3h-2V6h-2V5H4v1H2v1H0V4h2V3h2z', '#2651aa') +
      P('M5 7h6v1h2v3h-2v-1H5v1H3V8h2z', blue) +
      R(6, 12, 4, 3, ink) +
      R(7, 12, 2, 2, sky),
  ],
  bt: [
    16,
    P(
      'M6 0h3v1h1v1h1v1h1v1h1v2h-2v1h-1v2h1v1h2v2h-1v1h-1v1h-1v1H9v1H6v-5H5v1H4v1H2v-2h1v-1h1V9h1V7H4V6H3V5H2V3h2v1h1v1h1z',
      blue,
    ) + P('M8 3v3h1V5h1V4H9V3zm0 7v3h1v-1h1v-1H9v-1z', paper),
  ],
  Audio: [
    16,
    P('M1 5h3V4h1V3h1V2h1V1h2v14H7v-1H6v-1H5v-1H4v-1H1z') +
      R(2, 6, 3, 4, '#8486ad') +
      P('M5 6h1V5h1V4h1v8H7v-1H6v-1H5z', '#bfc6e5') +
      P('M10 5h1v1h1v4h-1v1h-1V9h1V7h-1zm2-2h1v1h1v2h1v4h-1v2h-1v1h-1v-2h1V5h-1z', blue),
  ],
  'USB & docks': [
    16,
    R(7, 9, 2, 7) +
      R(3, 6, 10, 6) +
      R(4, 7, 8, 4, '#46485f') +
      R(4, 1, 8, 6) +
      R(5, 2, 6, 4, '#d9dce4') +
      R(6, 3, 1, 2) +
      R(9, 3, 1, 2) +
      R(4, 8, 8, 1, sky) +
      R(6, 11, 4, 2),
  ],
  Storage: [
    16,
    P('M3 2h10v2h1v2h1v8H1V6h1V4h1z') +
      P('M4 3h8v2h1v2h1v2H2V7h1V5h1z', '#d7d5c9') +
      R(4, 3, 8, 1, paper) +
      R(2, 10, 12, 3, '#a9a6ae') +
      R(3, 11, 2, 1, mint) +
      R(7, 11, 6, 1, ink),
  ],
  System: [
    16,
    R(3, 3, 10, 10) +
      R(4, 4, 8, 8, '#6c6f83') +
      R(5, 5, 6, 6, '#373746') +
      R(6, 6, 1, 1, paper) +
      [4, 6, 8, 10]
        .map((x) => R(x, 1, 1, 2) + R(x, 13, 1, 2) + R(1, x, 2, 1) + R(13, x, 2, 1))
        .join(''),
  ],
  Input: [
    16,
    R(0, 4, 16, 9) +
      R(1, 5, 14, 7, '#e3e1d7') +
      [2, 5, 8, 11].map((x) => R(x, 6, 2, 1) + R(x + 1, 8, 2, 1)).join('') +
      R(4, 10, 8, 1, slate),
  ],
  Matched: [
    16,
    P(
      'M1 8V6h3v1h1v1h1V7h1V6h1V5h1V4h1V3h1V2h3v3h-1v1h-1v1h-1v1h-1v1H9v1H8v1H7v2H5v-1H4v-1H3v-1H2V8z',
      '#096437',
    ) +
      P(
        'M2 7h1v1h2v1h2V8h1V7h1V6h1V5h1V4h1V3h1v2h-1v1h-1v1h-1v1H9v1H8v1H7v1H5v-1H4V9H3V8H2z',
        '#38b35c',
      ),
  ],
  'Needs work': [
    16,
    P('M7 1h2v2h1v2h1v2h1v2h1v2h1v2h1v2H1v-2h1v-2h1V9h1V7h1V5h1V3h1z') +
      P('M7 4h2v2h1v2h1v2h1v2h1v2H3v-2h1v-2h1V8h1V6h1z', '#ff754f') +
      R(7, 6, 2, 5) +
      R(7, 12, 2, 1),
  ],
  'In progress': [
    16,
    R(3, 1, 10, 2, ink) +
      R(3, 13, 10, 2, ink) +
      P('M4 3h8v3h-1v1h-1v2h1v1h1v3H4v-3h1V9h1V7H5V6H4z') +
      P('M5 3h6v3h-1v1H9v2h1v1h1v3H5v-3h1V9h1V7H6V6H5z', paper) +
      R(5, 4, 6, 2, gold) +
      R(6, 6, 4, 1, gold) +
      R(7, 7, 2, 4, '#ed9f21') +
      R(6, 11, 4, 1, '#f09c29') +
      R(5, 12, 6, 1, gold),
  ],
  Review: [
    16,
    P('M5 1h6v1h2v2h1v2h1v4h-1v2h-1v1h-2v1H5v-1H3v-1H2v-2H1V6h1V4h1V2h2z', '#394477') +
      P('M5 2h6v1h2v3h1v4h-1v2h-2v1H5v-1H3v-2H2V6h1V3h2z', '#a0bffc') +
      P('M6 4h4v1h1v2h-1v1H9v1H7V7h2V5H7v1H5V5h1z') +
      R(7, 10, 2, 2),
  ],
  scan: [
    16,
    P(
      'M6 1h5v1h2V0h2v6H9V4h2V3H6v1H4v2H3v2H1V5h1V3h2V2h2zM1 10h6v2H5v1h5v-1h2v-2h1V8h2v3h-1v2h-2v1h-2v1H5v-1H3v2H1z',
    ),
  ],
  search: [
    16,
    P('M4 1h5v1h2v2h1v5h-1v1h1v1h1v1h1v1h1v2h-2v-1h-1v-1h-1v-1h-1v-1H9v1H4v-1H2V9H1V4h1V2h2z') +
      P('M4 3h5v1h1v5H9v1H4V9H3V4h1z', sky) +
      R(4, 4, 3, 1, paper) +
      R(4, 5, 1, 2, paper),
  ],
  folder: [
    16,
    P('M0 3h6v1h2v1h8v9H0z') +
      P('M1 4h4v1h2v1h8v7H1z', '#4e8cc8') +
      R(1, 7, 14, 6, sky) +
      R(1, 7, 14, 1, paper) +
      R(1, 8, 1, 5, '#d6f2ff') +
      R(14, 8, 1, 5, blue),
  ],
  file: [
    16,
    P('M2 0h8v1h1v1h1v1h1v1h1v12H2z') +
      P('M3 1h6v4h4v10H3z', paper) +
      R(10, 2, 1, 2, slate) +
      R(11, 3, 1, 1, slate) +
      [7, 9, 11].map((y) => R(5, y, 6, 1, slate)).join(''),
  ],
  stick: [
    16,
    R(5, 0, 6, 5) +
      R(6, 1, 4, 3, paper) +
      R(6, 2, 1, 1, slate) +
      R(9, 2, 1, 1, slate) +
      R(3, 4, 10, 11) +
      R(4, 15, 8, 1) +
      R(4, 5, 8, 9, slate) +
      R(4, 5, 7, 8, '#eeeadb') +
      R(4, 5, 7, 1, paper) +
      R(6, 7, 4, 3) +
      R(7, 8, 2, 1, mint) +
      [hot, gold, mint, blue].map((c, i) => R(4 + 2 * i, 11, 2, 2, c)).join(''),
  ],
  meter: [
    16,
    R(0, 12, 16, 2) +
      [4, 7, 10]
        .map(
          (v, i) => R(1 + 5 * i, 12 - v, 4, v) + R(2 + 5 * i, 13 - v, 2, v - 1, [mint, gold, blue][i]),
        )
        .join(''),
  ],
  checklist: [
    16,
    R(2, 1, 12, 15) +
      R(3, 2, 10, 13, paper) +
      R(5, 0, 6, 4) +
      R(6, 1, 4, 2, slate) +
      [5, 9, 12]
        .map((y, i) => R(4, y, 2, 2, i === 2 ? gold : mint) + R(7, y + 1, 5, 1, slate))
        .join(''),
  ],
  All: [16, [2, 6, 10].map((y) => R(1, y, 3, 3, blue) + R(6, y + 1, 9, 1)).join('')],
}
function icon(key, size = 16) {
  const [grid, body] = Icons[key] || Icons.System
  return svg(grid, body, size)
}
