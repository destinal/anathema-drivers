// SPDX-License-Identifier: MIT
'use strict'
const $ = (id) => document.getElementById(id)
const esc = (s) =>
  String(s ?? '').replace(
    /[&<>"']/g,
    (ch) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[ch],
  )
const mobile = matchMedia('(max-width:680px)')
const states = ['All', 'Needs work', 'In progress', 'Matched', 'Review']
const nameApp = 'Anathema Hardware Check'
const filename = 'Anathema-Hardware.txt'
let data = JSON.parse($('data').textContent)
let filter = 'All',
  sortKey = '',
  dir = 1,
  expanded = -1,
  busy = false,
  toastTimer,
  menuOwner,
  alive = !data.Static
let counts = new Map(),
  indexed = [],
  timer
const actionBtn = (cmd, text, primary = false) =>
  '<button class="bevel' +
  (primary ? ' primary' : '') +
  '" data-action="' +
  cmd +
  '">' +
  text +
  '</button>'
const external = (href, text) =>
  '<a href="' + esc(href) + '" rel="noopener noreferrer" target="_blank">' + esc(text) + '</a>'
function notify(s, delay = 4400) {
  clearTimeout(toastTimer)
  $('toast').textContent = s
  $('toast').hidden = false
  if (delay) toastTimer = setTimeout(() => ($('toast').hidden = true), delay)
}
function dialog(title, content, buttons) {
  $('dialogTitle').innerHTML = lettering(title, 17)
  $('content').innerHTML =
    content + '<div class="dialog-buttons">' + (buttons || actionBtn('dismiss', 'OK', true)) + '</div>'
  if (!$('panel').open) $('panel').showModal()
  $('content').querySelector('.primary')?.focus()
  $('panel').scrollTop = 0
  $('content').scrollTop = 0
}
function about() {
  dialog(
    'About Hardware Check',
    '<div class="intro">' +
      icon('mac', 80) +
      '<div><h3>' +
      nameApp +
      '</h3><p>Version ' +
      esc(data.Version) +
      ' · MIT license</p><p>' +
      data.Devices.length +
      ' devices in this report</p></div></div>' +
      '<p>The scan reads hardware descriptions locally. It does not install drivers or upload your inventory.</p>' +
      '<p>Make USB uses the official MIT-licensed ' +
      external(
        'https://github.com/summythq/anathema/tree/main/crates/anathema-flash',
        'Anathema writer',
      ) +
      '. It downloads only after you request an installer.</p>' +
      '<p>' +
      external(data.Repo + '/tree/' + data.SHA, 'destinal/anathema-drivers') +
      '<br>' +
      esc(data.Branch) +
      ' · ' +
      data.SHA.slice(0, 8) +
      ' · ' +
      esc(data.Date) +
      '<br>' +
      external(
        'https://github.com/destinal/anathema/tree/' + data.PolicySHA + '/crates/anathema-core/data',
        'Installer rules · ' + data.PolicySHA.slice(0, 8),
      ) +
      '</p>' +
      '<p class="sub">The results use 0.2.0 development rules. Check the released installer separately. It omits some built-in and third-party drivers. Research notes link to separate pull requests.</p>',
    actionBtn('license', 'Licenses') + actionBtn('guide', 'Read Me') + actionBtn('dismiss', 'OK', true),
  )
}
function guide() {
  const rows = [
    ['Needs work', 'No specific driver entry for a key function. Share the ID for investigation.'],
    ['In progress', 'There is a prototype, an optional driver or board-specific work to verify.'],
    ['Matched', 'A 0.2.0 driver lists the ID or supported range. Confirm it in your build.'],
    ['Review', 'A generic driver or the base OS may handle this device.'],
  ]
  dialog(
    'Read Me',
    '<h3>How to check your hardware</h3><p>Select any device to see its ID, the evidence and what to check next. Select a status to filter the list.</p><div class="legend">' +
      rows.map(([k, t]) => icon(k, 18) + '<strong>' + k + '</strong><span>' + t + '</span>').join('') +
      '</div>' +
      '<p>See <b>Performance</b> for release limits and <b>Boot Check</b> for items to verify before starting. A driver match may come from development work.</p><p>Use <b>Export Text</b> to save the full report, including system devices. The file starts with a prompt for a coding agent. Review it before sharing, or use <b>Copy for AI</b> to paste it yourself. Nothing is sent automatically.</p>' +
      '<p class="sub">' +
      (data.Static
        ? 'This is a saved report. Open the app on your computer for a new scan.'
        : 'Open Report reads a text file. On launch we check public driver and installer metadata on GitHub unless you used --offline. Use Update List to check again.') +
      '</p>',
    actionBtn('about', 'About') + actionBtn('dismiss', 'OK', true),
  )
}
function saveText() {
  const url = URL.createObjectURL(new Blob([data.Text], { type: 'text/plain;charset=utf-8' }))
  const a = document.createElement('a')
  a.href = url
  a.download = filename
  document.body.appendChild(a)
  a.click()
  a.remove()
  setTimeout(() => URL.revokeObjectURL(url), 60000)
  const msg = 'Check your downloads for ' + filename + '.'
  if ($('panel').open && $('saved')) $('saved').textContent = msg
  else notify(msg)
}
function preview() {
  dialog(
    'Text Report',
    '<div class="intro">' +
      icon('file', 32) +
      '<div><h3>' +
      filename +
      '</h3><p>All ' +
      data.Devices.length +
      ' devices · AI driver handoff included.</p></div></div><pre id="preview" tabindex="0">' +
      esc(data.Text) +
      '</pre><p id="saved" class="downloaded" role="status"></p>',
    actionBtn('dismiss', 'Close') +
      actionBtn('copy', 'Copy for AI') +
      actionBtn('export', icon('save', 18) + 'Export Text', true),
  )
}
function symbol(d) {
  if (/wi-?fi|wireless network/i.test(d.Name)) return 'wifi'
  if (/bluetooth/i.test(d.Name)) return 'bt'
  return d.Category
}
function setup() {
  $('brand').innerHTML = icon('logo', 24)
  document
    .querySelectorAll('[data-icon]')
    .forEach((el) => (el.innerHTML = icon(el.dataset.icon, +el.dataset.size || 16)))
  document.querySelectorAll('#menus [data-menu]').forEach((el) => {
    if (el.id !== 'brand') el.innerHTML = lettering(el.textContent, 16)
    el.setAttribute('aria-expanded', 'false')
  })
  $('title').innerHTML = lettering(nameApp, 18)
  $('speaker').innerHTML = icon('Audio', 18)
  $('current-app').innerHTML = icon('mac', 27)
  $('portrait').innerHTML = icon('mac', 80)
  const time = () =>
    ($('clock').textContent = new Date().toLocaleTimeString('en-US', {
      hour: 'numeric',
      minute: '2-digit',
    }))
  time()
  setInterval(time, 10000)
  document.querySelector('link[rel=icon]').href =
    'data:image/svg+xml,' + encodeURIComponent(icon('mac', 40))
}
function describe() {
  const m = data.Machine
  $('model').textContent = m.Model || 'Computer'
  $('model').title = $('model').textContent
  $('cpu').textContent = [
    m.CPU.replace(/ Processor$/, '').replace(/ [(]R[)]/g, ''),
    m.Memory ? m.Memory + ' RAM' : '',
  ]
    .filter(Boolean)
    .join(' · ')
  $('cpu').title = $('cpu').textContent
  const os = mobile.matches ? (m.OS || '').split(' (')[0] : m.OS
  $('os').textContent =
    [
      data.Static ? 'Saved report' : data.Imported ? 'Imported report' : '',
      os,
      m.BIOS ? 'BIOS ' + m.BIOS : '',
    ]
      .filter(Boolean)
      .join(' · ') || 'Hardware inventory'
  $('scan').hidden = !alive
  $('scan').lastElementChild.textContent = data.Imported ? 'This PC' : 'Rescan'
  $('refresh').hidden = !alive || data.Offline
  $('makeusb').hidden = !alive || data.Offline
  $('repository').href = data.Repo + '/tree/' + data.SHA
  $('source').href = $('repository').href
  $('source').title = 'View the driver list from ' + data.Date
  $('source').textContent = 'Drivers · ' + data.SHA.slice(0, 7)
  $('system').lastChild.textContent = mobile.matches ? 'System' : 'Include system devices'
}
function indexDevices() {
  indexed = data.Devices.map((d, i) => ({
    ...d,
    i,
    keywords: [d.Name, d.Bus, d.ID, d.Sub, d.Category, d.Driver, d.Rev, d.Slot, d.Status, d.Code]
      .join(' ')
      .toLowerCase(),
  }))
}
function reset() {
  describe()
  indexDevices()
  $('showSystem').checked = !indexed.some((d) => d.Category !== 'System')
  $('search').value = ''
  filter = 'All'
  expanded = -1
  sortKey = ''
  dir = 1
  draw()
}
function details(d) {
  const specs = [
    d.Bus + ' ' + d.ID,
    d.Sub ? 'Subsystem ' + d.Sub : '',
    d.Rev ? 'Rev ' + d.Rev : '',
    d.Code ? 'Class ' + d.Code : '',
    d.Slot ? 'Slot ' + d.Slot : '',
    d.Details,
  ].filter(Boolean)
  const pr = d.Link.includes('/pull/')
    ? 'View PR #' + d.Link.split('/').pop()
    : d.Link.endsWith('/compat.json')
      ? 'View installer compatibility'
      : d.Link.endsWith('/kexts.json')
        ? 'View installer driver list'
        : d.Link.includes('/blob/')
          ? 'View driver entry'
          : 'View driver repository'
  return (
    '<div class="details"><p class="meta">' +
    esc(specs.join(' · ')) +
    '</p><p>' +
    esc(d.Why) +
    '</p><p><strong>Next step</strong> &nbsp;' +
    esc(d.Next) +
    '</p>' +
    external(d.Link, pr + ' ↗') +
    '</div>'
  )
}
function row(d) {
  const open = d.i === expanded
  const label = d.Driver || 'No specific entry'
  return (
    '<div class="item"><button type="button" class="row grid" data-id="' +
    d.i +
    '" aria-expanded="' +
    open +
    '">' +
    '<span class="hardware"><span class="chevron"></span>' +
    icon(symbol(d), 27) +
    '<span class="hwname"><strong title="' +
    esc(d.Name) +
    '">' +
    esc(d.Name) +
    '</strong>' +
    '<span class="id">' +
    esc(
      mobile.matches
        ? d.Driver || d.Bus + ' ' + d.ID
        : d.Bus + ' ' + d.ID + (d.Slot ? '  ·  ' + d.Slot.replace(/^0000:/, '') : ''),
    ) +
    '</span></span></span>' +
    '<span class="driver" title="' +
    esc(label) +
    '">' +
    esc(d.Driver || '—') +
    '</span>' +
    '<span class="verdict" data-status="' +
    d.Status +
    '">' +
    icon(d.Status, 19) +
    esc(d.Status) +
    '</span></button>' +
    (open ? details(d) : '') +
    '</div>'
  )
}
function draw(scroll = 0) {
  const query = $('search').value.trim().toLowerCase(),
    show = $('showSystem').checked
  const devices = indexed.filter(
    (d) => (show || d.Category !== 'System') && query.split(/\s+/).every((t) => d.keywords.includes(t)),
  )
  counts = new Map(
    states.map((k) => [k, k === 'All' ? devices.length : devices.filter((d) => d.Status === k).length]),
  )
  $('filters').innerHTML = states
    .map(
      (k) =>
        '<button aria-pressed="' +
        (k === filter) +
        '" data-status="' +
        k +
        '">' +
        (k === 'All' ? '' : icon(k, 16)) +
        k +
        ' <span>' +
        counts.get(k) +
        '</span></button>',
    )
    .join('')
  const visible = devices.filter((d) => filter === 'All' || d.Status === filter)
  if (sortKey)
    visible.sort((a, b) => dir * a[sortKey].localeCompare(b[sortKey], undefined, { numeric: true }))
  document.querySelectorAll('[data-sort]').forEach((el) => {
    if (el.dataset.sort === sortKey) el.dataset.dir = dir === 1 ? 'asc' : 'desc'
    else delete el.dataset.dir
  })
  $('list').innerHTML = visible.length
    ? visible.map(row).join('')
    : '<div class="empty"><p>No devices match this view.</p><br>' +
      actionBtn('clear', 'Show All Devices') +
      '</div>'
  $('list').scrollTop = scroll
  $('counter').textContent = visible.length + ' of ' + indexed.length + ' devices'
  refreshRail()
}
function refreshRail() {
  const box = $('list'),
    track = $('track'),
    thumb = $('thumb')
  const range = box.scrollHeight - box.clientHeight,
    total = track.clientHeight
  thumb.hidden = range <= 0
  const size = Math.min(total, Math.max(24, (total * box.clientHeight) / (box.scrollHeight || 1)))
  thumb.style.height = Math.round(size) + 'px'
  thumb.style.top = Math.round(((total - size) * box.scrollTop) / (range || 1)) + 'px'
}
$('list').addEventListener('scroll', refreshRail)
new ResizeObserver(refreshRail).observe($('list'))
$('up').onclick = () => $('list').scrollBy(0, -55)
$('down').onclick = () => $('list').scrollBy(0, 55)
let grab = null
$('track').onpointerdown = (e) => {
  if (e.target !== $('thumb')) {
    $('list').scrollBy(
      0,
      (e.clientY < $('thumb').getBoundingClientRect().top ? -1 : 1) * $('list').clientHeight * 0.8,
    )
    return
  }
  $('track').setPointerCapture(e.pointerId)
  grab = { start: e.clientY, scroll: $('list').scrollTop }
}
$('track').onpointermove = (e) => {
  if (!grab) return
  const b = $('list'),
    scale =
      (b.scrollHeight - b.clientHeight) / Math.max(1, $('track').clientHeight - $('thumb').offsetHeight)
  b.scrollTop = grab.scroll + (e.clientY - grab.start) * scale
}
$('track').onlostpointercapture = () => {
  grab = null
}
$('search').addEventListener('input', () => {
  expanded = -1
  draw()
})
$('showSystem').onchange = () => {
  expanded = -1
  draw()
}
$('filters').onclick = (e) => {
  const b = e.target.closest('button')
  if (!b) return
  filter = b.dataset.status
  expanded = -1
  draw()
  $('filters').querySelector('[aria-pressed=true]').focus({ preventScroll: true })
}
$('list').onclick = (e) => {
  const b = e.target.closest('button[data-id]')
  if (!b) return
  const n = +b.dataset.id,
    old = b.getBoundingClientRect().top
  expanded = n === expanded ? -1 : n
  draw($('list').scrollTop)
  const item = $('list').querySelector('[data-id="' + n + '"]')
  $('list').scrollTop += item.getBoundingClientRect().top - old
  item.focus({ preventScroll: true })
  if (expanded >= 0) {
    const area = $('list').getBoundingClientRect(),
      rect = item.parentElement.getBoundingClientRect()
    if (rect.bottom > area.bottom)
      $('list').scrollTop += Math.min(rect.top - area.top, rect.bottom - area.bottom)
  }
}
$('columns').onclick = (e) => {
  const b = e.target.closest('button')
  if (!b) return
  const k = b.dataset.sort
  if (k !== sortKey) {
    sortKey = k
    dir = 1
  } else if (dir === 1) dir = -1
  else sortKey = ''
  expanded = -1
  draw()
}
function closeMenu() {
  if (menuOwner) menuOwner.setAttribute('aria-expanded', 'false')
  menuOwner = null
  $('menu').hidden = true
}
function openMenu(b) {
  const same = b === menuOwner
  closeMenu()
  if (same) return
  menuOwner = b
  b.setAttribute('aria-expanded', 'true')
  const menus = {
    brand: [
      ['about', 'About Hardware Check…'],
      ['license', 'Licenses…'],
    ],
    file: [
      ...(alive
        ? [['open', 'Open Report…'], ['scan', data.Imported ? 'Scan This PC' : 'Rescan'], null]
        : []),
      ...(alive && !data.Offline ? [['usb', 'Make USB…'], null] : []),
      ['preview', 'Preview Text…'],
      ['copy', 'Copy for AI'],
      ['export', 'Export Text'],
      ...(alive ? [['html', 'Save Web Report'], null, ['quit', 'Quit Hardware Check']] : []),
    ],
    view: [
      ['restore', 'Show Hardware Check'],
      ['performance', 'Performance…'],
      ['boot', 'Boot Check…'],
      null,
      ['system', 'Include System Devices', $('showSystem').checked ? '✓' : ''],
      ['clear', 'Clear Filters'],
      ['zoom', 'Zoom Window'],
      ...(alive && !data.Offline ? [null, ['refresh', 'Update Driver List']] : []),
    ],
    help: [
      ['guide', 'How to Read Results…'],
      ['repo', 'Driver Repository ↗'],
      ['about', 'About…'],
    ],
  }
  $('menu').innerHTML = menus[b.dataset.menu]
    .map((m) =>
      m
        ? '<button data-action="' + m[0] + '">' + m[1] + '<small>' + (m[2] || '') + '</small></button>'
        : '<hr>',
    )
    .join('')
  $('menu').hidden = false
  $('menu').style.left =
    Math.max(1, Math.min(b.getBoundingClientRect().left, innerWidth - $('menu').offsetWidth - 3)) + 'px'
}
function restore() {
  $('desktop').classList.remove('away')
  $('restore').hidden = true
  $('window').hidden = false
}
async function update(cmd, file) {
  if (!alive || busy) return
  busy = true
  const old = data.SHA
  const searching = cmd === 'refresh'
  $('refresh').disabled = $('scan').disabled = true
  notify(
    searching
      ? 'Checking the driver list on GitHub…'
      : cmd === 'scan'
        ? 'Reading hardware…'
        : 'Opening your report…',
    0,
  )
  try {
    const res = await fetch(cmd, {
      method: 'POST',
      body: file || null,
      credentials: 'omit',
      cache: 'no-store',
    })
    if (!res.ok) throw Error((await res.text()).trim())
    data = await res.json()
    if (searching) {
      driverStatus = 'Drivers current'
      showSources()
    }
    restore()
    reset()
    notify(
      searching
        ? old === data.SHA
          ? 'The driver list is up to date.'
          : 'Updated the driver list to ' + data.SHA.slice(0, 8) + '.'
        : cmd === 'scan'
          ? 'Scan complete.'
          : 'Report opened. Driver matches recalculated.',
    )
  } catch (err) {
    if (searching) {
      driverStatus = 'Using saved drivers'
      showSources()
    }
    notify(
      err instanceof TypeError
        ? 'The local session closed. Reopen Hardware Check to scan again.'
        : err.message,
      7800,
    )
  } finally {
    busy = false
    $('refresh').disabled = $('scan').disabled = false
  }
}
function loadFile(file) {
  if (!file || !alive || wizardOpen) return
  if (file.size > 1048576) {
    notify('Choose a text report smaller than 1 MiB.')
    return
  }
  update('open', file)
}
$('file').onchange = (e) => {
  loadFile(e.target.files[0])
  e.target.value = ''
}
document.addEventListener('dragover', (e) => e.preventDefault())
document.addEventListener('drop', (e) => {
  e.preventDefault()
  if (!$('panel').open) loadFile(e.dataTransfer.files[0])
})
async function action(cmd) {
  switch (cmd) {
    case 'performance':
    case 'boot':
      showAssessment(cmd)
      break
    case 'usb':
      openUSB()
      break
    case 'refresh':
      if (!wizardOpen && !mediaState?.Busy) sendMedia('check')
      await update(cmd)
      break
    case 'scan':
      await update(cmd)
      break
    case 'open':
      $('file').click()
      break
    case 'html':
      location.assign('save')
      break
    case 'export':
      saveText()
      break
    case 'preview':
      preview()
      break
    case 'about':
      about()
      break
    case 'license':
      dialog(
        'Licenses',
        '<p>Original software and artwork released under the MIT license. Go and x/sys retain their BSD notices.</p><pre>' +
          esc(JSON.parse($('terms').textContent)) +
          '</pre>',
      )
      break
    case 'guide':
      guide()
      break
    case 'repo':
      $('repository').click()
      break
    case 'dismiss':
      if (!lockedWrite()) $('panel').close()
      break
    case 'copy':
      try {
        await navigator.clipboard.writeText(data.Text)
        if ($('panel').open && $('saved'))
          $('saved').textContent = 'AI handoff and hardware report copied.'
        else notify('AI handoff and hardware report copied. Review before pasting.')
      } catch {
        if (!$('panel').open || !$('preview')) preview()
        const range = document.createRange()
        range.selectNodeContents($('preview'))
        const sel = getSelection()
        sel.removeAllRanges()
        sel.addRange(range)
        $('saved').textContent = 'Text selected. Use your device’s Copy command.'
      }
      break
    case 'system':
      $('showSystem').click()
      break
    case 'clear':
      $('search').value = ''
      filter = 'All'
      expanded = -1
      sortKey = ''
      $('showSystem').checked = true
      restore()
      draw()
      break
    case 'restore':
      restore()
      break
    case 'minimize':
      $('window').hidden = true
      $('restore').hidden = false
      $('desktop').classList.add('away')
      break
    case 'zoom': {
      restore()
      const title = $('window').classList.toggle('big') ? 'Restore down' : 'Maximize'
      $('zoom').title = title
      $('zoom').setAttribute('aria-label', title)
      break
    }
    case 'quit':
      if (lockedWrite()) return
      if (data.Static) {
        action('minimize')
        break
      }
      if (alive) {
        try {
          const res = await fetch('quit', { method: 'POST', keepalive: true })
          if (!res.ok) {
            notify((await res.text()).trim())
            return
          }
        } catch {}
      }
      clearInterval(timer)
      $('end').hidden = false
      $('menus').hidden = $('desktop').hidden = $('toast').hidden = true
      alive = false
      document.title = 'Hardware Check closed'
      break
  }
}
document.addEventListener('click', (e) => {
  const entry = e.target.closest('[data-menu]')
  if (entry) {
    openMenu(entry)
    return
  }
  const target = e.target.closest('[data-action]')
  closeMenu()
  if (target) action(target.dataset.action)
})
document.addEventListener('keydown', (e) => {
  if (e.key === 'Escape') closeMenu()
  if (menuOwner && ['ArrowDown', 'ArrowUp'].includes(e.key)) {
    e.preventDefault()
    const buttons = Array.from($('menu').querySelectorAll('button')),
      n = buttons.indexOf(document.activeElement)
    buttons[(n + (e.key === 'ArrowDown' ? 1 : -1) + buttons.length) % buttons.length].focus()
  }
})
document.querySelector('#window .titlebar').ondblclick = (e) => {
  if (!e.target.closest('button')) action('zoom')
}
mobile.addEventListener('change', () => {
  describe()
  draw($('list').scrollTop)
})
setup()
reset()
if (alive)
  timer = setInterval(
    () =>
      fetch('ping', { cache: 'no-store' }).catch(() => {
        clearInterval(timer)
        alive = false
        describe()
        notify('Reopen the app for a new scan. Your current report is still available.')
      }),
    30000,
  )
