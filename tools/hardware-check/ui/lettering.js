// SPDX-License-Identifier: MIT
// Small hand-drawn bitmap lettering for the window furniture. The actual
// menu text is also present for screen readers, zoom and forced colors.
const letters = {
  A: '0c1e3333333f333333',
  B: '3e3333333e3333333e',
  C: '1e333030303030331e',
  D: '3c363333333333363c',
  E: '3f3030303e3030303f',
  F: '3f3030303e30303030',
  G: '1e333030373333331e',
  H: '333333333f33333333',
  I: '0f060606060606060f',
  J: '0f030303030333331e',
  K: '3333363c383c363333',
  L: '30303030303030303f',
  M: '6363777f6b63636363',
  N: '33333b3b3f37373333',
  O: '1e333333333333331e',
  P: '3e3333333e30303030',
  Q: '1e33333333333b361d',
  R: '3e3333333e36333333',
  S: '1e3330301e0303331e',
  T: '3f0c0c0c0c0c0c0c0c',
  U: '33333333333333331e',
  V: '3333333333331e1e0c',
  W: '63636363636b7f7763',
  X: '3333331e0c1e333333',
  Y: '3333331e0c0c0c0c0c',
  Z: '3f0303060c1830303f',
  a: '00001e03031f33331f',
  b: '30303e33333333333e',
  c: '00001e33303030331e',
  d: '03031f33333333331f',
  e: '00001e33333f30331e',
  f: '070c0c1e0c0c0c0c0c',
  g: '00001f333333331f031e',
  h: '30303e333333333333',
  i: '030003030303030303',
  j: '0300030303030303030e',
  k: '18181b1b1e1c1e1b1b',
  l: '030303030303030303',
  m: '0000766b6b6b6b6b6b',
  n: '00003e333333333333',
  o: '00001e33333333331e',
  p: '00003e333333333e3030',
  q: '00001f333333331f0303',
  r: '00001b1e1818181818',
  s: '00001f30301e03033e',
  t: '0c0c1f0c0c0c0c0c07',
  u: '00003333333333331f',
  v: '0000333333331e1e0c',
  w: '00006363636b6b6b36',
  x: '000033331e0c1e3333',
  y: '000033333333331f031e',
  z: '00003f03060c18303f',
  0: '1e333333333333331e',
  1: '03070f030303030303',
  2: '1e330303061830303f',
  3: '3e0303060e0303331e',
  4: '060e1e36363f060606',
  5: '3f30303e030303331e',
  6: '0e18303e333333331e',
  7: '3f030306060c0c1818',
  8: '1e3333331e3333331e',
  9: '1e3333331f0303061c',
  '-': '000000001f00000000',
  ':': '000003030000030300',
  '.': '000000000000000303',
}
function lettering(s, height = 16) {
  let x = 0,
    shape = ''
  for (const c of s) {
    if (!letters[c]) {
      x += 4
      continue
    }
    const rows = letters[c].match(/../g).map((n) => parseInt(n, 16)),
      w = Math.ceil(Math.log2(Math.max(...rows) + 1))
    rows.forEach((row, y) => {
      for (let j = 0; j < w; j++)
        if (row & (1 << (w - 1 - j))) shape += 'M' + (x + j) + ' ' + y + 'h1v1h-1z'
    })
    x += w + 1
  }
  return (
    '<span class="pixel"><span class="sr">' +
    s +
    '</span><svg aria-hidden="true" viewBox="0 0 ' +
    x +
    ' 10" width="' +
    Math.round((x * height) / 10) +
    '" height="' +
    height +
    '" shape-rendering="crispEdges" fill="currentColor"><path d="' +
    shape +
    '"/></svg></span>'
  )
}
