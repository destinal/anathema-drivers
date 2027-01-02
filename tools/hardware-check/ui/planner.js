// SPDX-License-Identifier: MIT
// Driver metadata and the released installer are independent sources.
// Opening the app never starts the writer or enumerates installation targets.
let driverStatus = data.Static ? 'Saved report' : data.Offline ? 'Offline' : 'Checking GitHub…'
let mediaState,
  mediaTimer,
  lastView = '',
  wizardOpen = false,
  posting = false,
  pendingChoice = '',
  authorizing = false
const canFetch = () => alive && !data.Offline
const lockedWrite = () => authorizing || mediaState?.Phase === 'writing'
const releaseURL = (version) =>
  'https://github.com/summythq/anathema/releases/tag/installer-v' + version
function showSources() {
  const version = mediaState?.Release?.Version
  const state =
    driverStatus +
    (version ? ' · Installer ' + version : mediaState?.Phase === 'error' ? ' · Installer offline' : '')
  $('freshness').textContent = state
  $('freshness').title = state + ' · ' + data.Date
  $('makeusb').title = version
    ? 'Make an Anathema ' + version + ' installer'
    : 'Check the latest stable installer'
  $('source').title = driverStatus + ' · ' + data.Date
}
async function autoDrivers() {
  const snapshot = data
  try {
    const result = await fetch('refresh', { method: 'POST', credentials: 'omit', cache: 'no-store' })
    if (!result.ok) throw Error()
    const fresh = await result.json()
    driverStatus = 'Drivers current'
    if (snapshot === data && (fresh.SHA !== snapshot.SHA || fresh.PolicySHA !== snapshot.PolicySHA)) {
      data = fresh
      describe()
      indexDevices()
      draw($('list').scrollTop)
      notify('Driver list updated to ' + fresh.SHA.slice(0, 8) + '.')
    }
  } catch {
    driverStatus = 'Using saved drivers'
  }
  showSources()
}
function heading(art, title, sub) {
  return (
    '<div class="intro plan-heading">' +
    icon(art, 48) +
    '<div><h3>' +
    esc(title) +
    '</h3><p class="sub">' +
    sub +
    '</p></div></div>'
  )
}
function showAssessment(cmd) {
  const boot = cmd === 'boot',
    a = data.Assessment
  const live = mediaState?.Release?.Version
  const rows = boot ? a.Boot : a.Performance
  let title = boot ? 'Before you boot' : 'What to expect'
  const n = rows.filter((o) => o.Level === 'Blocked').length
  let sub = boot
    ? n
      ? n + ' blocking ' + (n === 1 ? 'item' : 'items') + ' to review'
      : 'Check the target PC before installing.'
    : 'Estimates for ' + esc(data.Machine.Model || 'this computer')
  let info = heading(boot ? 'checklist' : 'meter', title, sub)
  info +=
    '<div class="scope">' +
    external(a.Source, 'Anathema ' + a.Version + ' release notes') +
    (live && live !== a.Version
      ? ' · ' + external(releaseURL(live), 'Newer release ' + live + ' available')
      : '') +
    '</div>'
  if (live && live !== a.Version)
    info +=
      '<p class="warning">These notes cover ' +
      esc(a.Version) +
      '. Review the newer release before starting.</p>'
  info +=
    '<div class="facts" tabindex="0" aria-label="Review all checks">' +
    rows
      .map((o) => {
        const type = ['Ready', 'Detected'].includes(o.Level)
          ? 'good'
          : o.Level === 'Blocked'
            ? 'bad'
            : ['Estimate', 'Check'].includes(o.Level)
              ? 'info'
              : 'warn'
        const ico = { good: 'Matched', warn: 'In progress', bad: 'Needs work', info: 'Review' }[type]
        return (
          '<section><div><b>' +
          esc(o.Label) +
          '</b><strong class="' +
          type +
          '">' +
          icon(ico, 16) +
          esc(o.Level) +
          '</strong></div><p>' +
          esc(o.Text) +
          '</p></section>'
        )
      })
      .join('') +
    '</div>'
  info +=
    '<p class="sub">' +
    (boot
      ? 'These checks do not change your firmware or disks. Verify your backup and recovery keys before changing settings.'
      : 'These are estimates. Development results are separate from the installer. A driver match cannot predict frame rates.') +
    '</p>'
  dialog(
    boot ? 'Boot Check' : 'Performance',
    info,
    actionBtn('dismiss', 'Close') +
      (boot && canFetch()
        ? actionBtn('usb', 'Make USB…', true)
        : boot
          ? actionBtn('performance', 'Performance', true)
          : actionBtn('boot', 'Boot Check', true)),
  )
}
function showBytes(n) {
  return n >= 1e9 ? (n / 1e9).toFixed(1) + ' GB' : Math.ceil(n / 1e6) + ' MB'
}
function driveBlock(d) {
  const vols =
    (d.Volumes || []).join(', ') ||
    (d.Partitions ? d.Partitions + ' partition' + (d.Partitions === 1 ? '' : 's') : 'No volume names')
  return (
    '<div class="drive">' +
    icon('stick', 36) +
    '<div><b>' +
    esc(d.Model || d.ID) +
    ' · ' +
    showBytes(d.Size) +
    '</b><small>' +
    esc(d.ID) +
    ' · ' +
    (d.Serial ? 'Serial ' + esc(d.Serial) : 'No serial number') +
    '</small><small>' +
    esc(vols) +
    '</small></div></div>'
  )
}
function stepStrip(num) {
  return (
    '<ol class="steps">' +
    ['Installer', 'Drive', 'Erase', 'Finish']
      .map(
        (label, i) =>
          '<li ' +
          (num === i ? 'aria-current="step"' : num > i ? 'class="past"' : '') +
          '>' +
          (i + 1) +
          ' ' +
          label +
          '</li>',
      )
      .join('') +
    '</ol>'
  )
}
function wizardBtn(cmd, text, primary = false) {
  return (
    '<button class="bevel' +
    (primary ? ' primary' : '') +
    '" data-media="' +
    cmd +
    '">' +
    text +
    '</button>'
  )
}
function meter(v) {
  const measured = v.Total > 0
  const pc = measured ? Math.max(0, Math.min(100, Math.floor((100 * v.Done) / v.Total))) : 0
  return (
    '<div class="meter" role="progressbar" aria-label="Installer progress" ' +
    (measured ? 'aria-valuenow="' + pc + '"' : '') +
    '><div ' +
    (measured ? 'style="width:' + pc + '%"' : 'class="wait"') +
    '></div></div><div class="amount">' +
    (measured ? showBytes(v.Done) + ' / ' + showBytes(v.Total) + ' · ' + pc + '%' : 'Working…') +
    '</div>'
  )
}
function drawWizard() {
  if (!wizardOpen) return
  const s = mediaState,
    phase = s?.Phase || 'checking',
    rel = s?.Release || {}
  const signature = JSON.stringify([
    phase,
    rel,
    s?.Message,
    s?.Done,
    s?.Total,
    s?.Options,
    s?.Ticket,
    s?.Choice,
    s?.Steps,
  ])
  if (signature === lastView) return
  lastView = signature
  const close = actionBtn('dismiss', 'Close')
  let content = '',
    buttons = close
  const version = rel.Version ? 'Anathema ' + rel.Version : 'Anathema'
  const label = 'Make USB'
  switch (phase) {
    case 'intro':
      if (!rel.Version) {
        content = heading('stick', 'Finding the installer', 'Checking the latest stable release…')
        break
      }
      content = stepStrip(0) + heading('stick', version, 'Online installer for 64-bit x86 PCs')
      content +=
        '<div class="paper"><h4>Make a bootable USB drive</h4><p>Use a spare USB drive of at least <b>2 GB</b>. Unplug other external drives first.</p><p>The PC you boot will need internet to finish the installation.</p></div>'
      content +=
        '<p class="warning"><b>The selected drive will be erased.</b> You’ll choose it and confirm before anything is written.</p>'
      content +=
        '<p class="sub">' +
        external(releaseURL(rel.Version), 'Release notes') +
        ' · Up to ' +
        showBytes(rel.BundleBytes + rel.ImageBytes) +
        ' for the verified writer and image.</p>'
      buttons = close + wizardBtn('prepare', 'Get Installer', true)
      break
    case 'checking':
      content =
        stepStrip(0) +
        heading('stick', 'Finding the installer', 'Checking the latest stable release…') +
        meter({})
      break
    case 'getting':
      content =
        stepStrip(0) +
        heading('stick', version, esc(s.Message)) +
        meter(s) +
        '<p class="sub">Plug in the USB drive now. You can cancel this download.</p>'
      buttons = wizardBtn('cancel', 'Cancel')
      break
    case 'choose': {
      content =
        stepStrip(1) + heading('stick', 'Choose a USB drive', esc(version) + ' · Image verified')
      const options = s.Options || []
      content +=
        '<div class="paper"><p>Only eligible USB drives on <b>this computer</b> can be selected.</p>'
      if (!options.length)
        content += s.Message
          ? '<div class="empty-drive">' + esc(s.Message) + '</div>'
          : '<div class="empty-drive">No USB drive found.<br>Plug in a spare drive of at least 2 GB.</div>'
      for (const d of options) {
        content +=
          '<div class="candidate">' +
          driveBlock(d) +
          (d.OK && d.Token
            ? '<button class="bevel mini" data-media="choose" data-token="' +
              esc(d.Token) +
              '">Choose</button>'
            : '<p class="warning">' + esc(d.Why || 'Unplug other drives and try again.') + '</p>') +
          '</div>'
      }
      content +=
        '</div><p class="sub">Check the name and capacity. The list refreshes every two seconds.</p>'
      buttons = close + wizardBtn('list', 'Look Again', true)
      break
    }
    case 'confirm': {
      const d = s.Choice
      content =
        stepStrip(2) + heading('stick', 'Confirm the erase', esc(version) + ' · Check the entire drive')
      content +=
        '<div class="paper">' +
        driveBlock(d) +
        '</div><p class="warning"><b>Everything on this drive will be lost.</b> This includes all partitions and files.</p>'
      content +=
        '<label for="typed">Type <b class="confirm-name">' +
        esc(d.Confirm) +
        '</b> to confirm.</label><input id="typed" autocomplete="off" autocorrect="off" autocapitalize="off" maxlength="512" spellcheck="false">'
      content +=
        '<label class="consent"><input type="checkbox" id="erase-ok"><span>I agree to erase this entire USB drive.</span></label><p class="sub">Your system may ask for administrator approval. You cannot cancel once writing begins.</p>'
      buttons =
        wizardBtn('back', 'Back') +
        '<button class="bevel danger" id="do-write" disabled data-media="write">Erase and Write</button>'
      break
    }
    case 'writing':
      content =
        stepStrip(3) +
        heading('stick', 'Creating your installer', esc(s.Message)) +
        driveBlock(s.Choice) +
        meter(s) +
        '<p class="warning"><b>Do not unplug the USB drive.</b> Wait for verification. Writing cannot be cancelled.</p>'
      buttons = '<span class="sub">Keep this window open.</span>'
      break
    case 'done': {
      content =
        stepStrip(3) +
        heading('Matched', 'Your USB is ready', esc(version) + ' · Written and verified') +
        '<div class="paper">' +
        driveBlock(s.Choice) +
        '<ol class="next">' +
        (s.Steps?.length
          ? s.Steps
          : [
              'Safely eject the USB drive.',
              'Connect it to the target PC and open its one-time boot menu.',
              'Choose the UEFI USB entry and follow the installer.',
            ]
        )
          .map((t) => '<li>' + esc(t) + '</li>')
          .join('') +
        '</ol></div>'
      buttons = wizardBtn('reset', 'Make Another') + actionBtn('dismiss', 'Done', true)
      break
    }
    case 'error':
      content =
        heading('Needs work', 'Installer stopped', esc(version)) +
        '<div class="paper"><p>' +
        esc(s.Message) +
        '</p></div><p class="sub">Your scan is still available. ' +
        external('https://github.com/summythq/anathema/releases', 'Official releases') +
        '</p>'
      buttons = close + wizardBtn('check', 'Try Again', true)
      break
  }
  dialog(
    label,
    '<div id="wizard">' + content + '<p id="media-alert" role="alert" hidden></p></div>',
    buttons,
  )
  $('panel').querySelector('[data-action=dismiss]').disabled = lockedWrite()
  if (phase === 'confirm') {
    const validate = () => {
      $('do-write').disabled =
        !$('erase-ok').checked ||
        $('typed').value.trim().toLowerCase() !== s.Choice.Confirm.trim().toLowerCase()
    }
    $('typed').addEventListener('input', validate)
    $('erase-ok').addEventListener('change', validate)
    $('typed').focus({ preventScroll: true })
  }
}
function pollMedia() {
  clearTimeout(mediaTimer)
  const s = mediaState
  if (!canFetch() || !s) return
  if (s.Busy && (wizardOpen || s.Phase === 'checking' || lockedWrite()))
    mediaTimer = setTimeout(() => sendMedia(), 380)
  else if (wizardOpen && s.Phase === 'choose') mediaTimer = setTimeout(() => sendMedia('list'), 2000)
}
async function sendMedia(command = '', extra = {}) {
  if (!canFetch()) return
  // A drive enumeration may overlap a click. Keep only the selected
  // attachment token, never an erase request or a confirmation.
  if (command === 'choose' && (posting || mediaState?.Busy)) {
    pendingChoice = extra.Token
    return
  }
  if (posting) return
  clearTimeout(mediaTimer)
  posting = true
  if (command === 'write') {
    authorizing = true
    $('do-write').disabled = true
    $('panel').querySelector('[data-action=dismiss]').disabled = true
  }
  try {
    const options = { credentials: 'omit', cache: 'no-store' }
    if (command)
      Object.assign(options, {
        method: 'POST',
        headers: { 'X-Hardware-Check': 'media', 'Content-Type': 'application/json' },
        body: JSON.stringify({ Command: command, ...extra }),
      })
    const res = await fetch('media', options)
    if (!res.ok) throw Error((await res.text()).trim())
    mediaState = await res.json()
    authorizing = false
    if (mediaState.Phase === 'writing' && !wizardOpen) {
      wizardOpen = true
      lastView = ''
    }
    showSources()
    drawWizard()
    if (pendingChoice && !mediaState.Busy) {
      const token = pendingChoice
      pendingChoice = ''
      if (wizardOpen && mediaState.Phase === 'choose') {
        if (mediaState.Options?.some((item) => item.Token === token && item.OK)) {
          mediaTimer = setTimeout(() => {
            if (wizardOpen && mediaState.Phase === 'choose') sendMedia('choose', { Token: token })
          }, 0)
          return
        }
        $('media-alert').hidden = false
        $('media-alert').textContent = 'That drive changed. Check the list and choose again.'
      }
    }
    pollMedia()
  } catch (err) {
    pendingChoice = ''
    if (wizardOpen && !mediaState) {
      mediaState = {
        Phase: 'error',
        Message: 'Could not check the release. Reopen the app or try again.',
      }
      drawWizard()
    }
    if (wizardOpen) {
      if ($('media-alert')) {
        $('media-alert').hidden = false
        $('media-alert').textContent =
          err instanceof TypeError
            ? 'Lost contact with Hardware Check. Check the app before removing the drive.'
            : err.message
      }
      if (
        command === 'write' ||
        lockedWrite() ||
        command === 'choose' ||
        command === 'list' ||
        command === 'back'
      )
        mediaTimer = setTimeout(() => {
          lastView = ''
          sendMedia()
        }, 950)
    }
  } finally {
    posting = false
  }
}
function openUSB() {
  if (!canFetch()) return
  wizardOpen = true
  lastView = ''
  drawWizard()
  if (!mediaState || (mediaState.Phase === 'intro' && !mediaState.Release.Version)) sendMedia('check')
  else sendMedia()
}
$('panel').addEventListener('click', (e) => {
  const b = e.target.closest('[data-media]')
  if (!b || !wizardOpen || b.disabled) return
  const cmd = b.dataset.media
  if (cmd === 'write')
    return sendMedia('write', {
      Ticket: mediaState.Ticket,
      Typed: $('typed').value,
      Erase: $('erase-ok').checked,
    })
  if (cmd === 'choose') return sendMedia('choose', { Token: b.dataset.token })
  if (cmd === 'prepare') return sendMedia('prepare', { Version: mediaState.Release.Version })
  sendMedia(cmd)
})
$('panel').addEventListener('cancel', (e) => {
  if (lockedWrite()) e.preventDefault()
})
$('panel').addEventListener('close', () => {
  if (!wizardOpen) return
  wizardOpen = false
  pendingChoice = ''
  if (mediaState?.Phase === 'getting') sendMedia('cancel')
  else if (['choose', 'confirm', 'done'].includes(mediaState?.Phase)) sendMedia('reset')
})
window.addEventListener('beforeunload', (e) => {
  if (lockedWrite()) {
    e.preventDefault()
    e.returnValue = true
  }
})
showSources()
if (canFetch()) {
  autoDrivers()
  sendMedia('check')
}
