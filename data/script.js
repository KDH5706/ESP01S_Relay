'use strict';

const $ = id => document.getElementById(id),
  text = (id, v) => $(id).textContent = v ?? '—';

let online = false,
  busy = false,
  stopping = false,
  starting = false,
  config = null,
  polling = false,
  toastTimer,
  sample = null;


// 브라우저별 화면 테마 설정
function initializeTheme() {
  const mode = $('themeMode');
  const storageKey = 'esp01s-theme-mode';
  const modes = new Set(['light', 'dark', 'auto']);
  const defaultLocation = { latitude: 37.5665, longitude: 126.9780 };
  let sunTimes = null;
  let loading = false;
  let timer;

  function localDateKey(date) {
    const month = String(date.getMonth() + 1).padStart(2, '0');
    const day = String(date.getDate()).padStart(2, '0');
    return `${date.getFullYear()}-${month}-${day}`;
  }

  function getLocation() {
    return new Promise(resolve => {
      if (!window.isSecureContext || !navigator.geolocation) {
        resolve(defaultLocation);
        return;
      }

      navigator.geolocation.getCurrentPosition(
        ({ coords }) => resolve(coords),
        () => resolve(defaultLocation),
        { enableHighAccuracy: false, timeout: 8000, maximumAge: 43200000 }
      );
    });
  }

  async function loadSunTimes(dateKey) {
    loading = true;
    let timeout;

    try {
      const { latitude, longitude } = await getLocation();
      if (mode.value !== 'auto') return;

      const params = new URLSearchParams({
        lat: String(latitude),
        lng: String(longitude),
        date: dateKey,
        formatted: '0'
      });
      const controller = new AbortController();
      timeout = setTimeout(() => controller.abort(), 8000);
      const response = await fetch(`https://api.sunrise-sunset.org/json?${params}`, {
        cache: 'no-store',
        signal: controller.signal
      });

      if (!response.ok) throw Error('HTTP ' + response.status);

      const data = await response.json();
      const begin = Date.parse(data.results?.civil_twilight_begin);
      const end = Date.parse(data.results?.civil_twilight_end);

      if (data.status !== 'OK' || !Number.isFinite(begin) || !Number.isFinite(end) || begin >= end) {
        throw Error('잘못된 시민박명 응답');
      }

      sunTimes = { dateKey, begin, end };
    } catch (error) {
      console.warn('시민박명 조회 실패. 기본 전환 시간을 사용합니다.', error);
      sunTimes = { dateKey };
    } finally {
      clearTimeout(timeout);
      loading = false;
      updateTheme();
    }
  }

  function updateTheme() {
    let dark = mode.value === 'dark';

    if (mode.value === 'auto') {
      const now = new Date();
      const dateKey = localDateKey(now);
      const today = sunTimes?.dateKey === dateKey ? sunTimes : null;

      if (today?.begin !== undefined) {
        dark = now < today.begin || now >= today.end;
      } else {
        const minutes = now.getHours() * 60 + now.getMinutes();
        dark = minutes < 5 * 60 + 30 || minutes >= 20 * 60;
      }

      if (!today && !loading) void loadSunTimes(dateKey);
    }

    document.documentElement.classList.toggle('dark', dark);
  }

  function applyMode() {
    clearInterval(timer);
    $('themeHint').hidden = mode.value !== 'auto';
    updateTheme();

    if (mode.value === 'auto') timer = setInterval(updateTheme, 1000);
  }

  try {
    const savedMode = localStorage.getItem(storageKey);
    if (modes.has(savedMode)) mode.value = savedMode;
  } catch (error) {
    console.warn('저장된 테마를 불러올 수 없습니다.', error);
  }

  mode.addEventListener('change', () => {
    applyMode();

    try {
      localStorage.setItem(storageKey, mode.value);
    } catch (error) {
      console.warn('테마를 저장할 수 없습니다.', error);
    }
  });

  document.addEventListener('visibilitychange', () => {
    if (!document.hidden) updateTheme();
  });
  applyMode();
}


// API 요청
async function api(path, method = 'GET', body) {
  const controller = new AbortController(),
    timer = setTimeout(() => controller.abort(), 8000);

  try {
    const r = await fetch('/api' + path, {
      method,
      credentials: 'same-origin',
      cache: 'no-store',
      signal: controller.signal,

      headers: {
        Accept: 'application/json',
        ...(body !== undefined
          ? { 'Content-Type': 'application/json' }
          : {})
      },

      ...(body !== undefined
        ? { body: JSON.stringify(body) }
        : {})
    });

    if (!r.ok) {
      // Keep the HTTP code and surface server-side conflict/busy details.
      let detail = '';
      try { detail = (await r.json()).message || ''; } catch {}
      throw Object.assign(Error('HTTP ' + r.status + (detail ? ': ' + detail : '')), { status: r.status });
    }

    const data = await r.json();

    if (data.success === false) {
      throw Error(data.message || '요청 실패');
    }

    return data;
  } finally {
    clearTimeout(timer);
  }
}


// 알림 메시지
function notify(message) {
  text('toast', message);

  $('toast').hidden = false;

  clearTimeout(toastTimer);

  toastTimer = setTimeout(
    () => $('toast').hidden = true,
    4500
  );
}


// 버튼 활성화 및 비활성화
function controls() {
  for (const id of [
    'on',
    'saveName',
    'backup',
    'restore',
    'reboot',
    'reset',
    'scan'
  ]) {
    $(id).disabled = !online || busy || stopping;
  }
  $('off').disabled = !online || stopping;

  document.querySelectorAll('form button[type=submit]')
    .forEach(b => {
      b.disabled =
        !online ||
        busy ||
        switching ||
        !config;
    });
}


// 연결 끊김 처리
function disconnected() {
  online = false;
  sample = null;

  text('connection', '연결 끊김');

  $('connection').classList.remove('online');

  text('state', 'UNKNOWN');
  text('gpio', 'GPIO —');

  $('powerIcon').classList.remove('active');

  text('remaining', '상태 확인 불가');

  $('progress').value = 0;

  for (const id of [
    'staStatus',
    'staIp',
    'apStatus',
    'apIp',
    'rssi',
    'uptime',
    'mode'
  ]) {
    text(id, '—');
  }

  controls();
}


// 대시보드 상태 표시
function render(s) {
  const r = s.relay || {},
    w = s.wifi || {},
    sys = s.system || {},
    i = r.inching || {};

  if (typeof r.state !== 'boolean') {
    throw Error('잘못된 상태 응답');
  }

  online = true;

  text('connection', live ? '연결됨 · SSE' : '연결됨 · REST');

  $('connection').classList.add('online');

  text('state', r.state ? 'ON' : 'OFF');
  const gpio = Number.isInteger(r.gpio) ? `GPIO${r.gpio}` : 'GPIO';
  text('gpio', `${gpio} ${r.state ? 'LOW' : 'HIGH'}`);

  $('powerIcon').classList.toggle('active', r.state);

  text(
    'mode',
    i.enabled
      ? '인칭 모드 · ' + (i.durationMs / 1000) + '초'
      : '일반 모드'
  );

  sample = i.running
    ? {
      remaining: Number(i.remainingMs) || 0,
      duration: Number(i.activeDurationMs || i.durationMs) || 1,
      at: performance.now()
    }
    : null;

  if (!sample) {
    text('remaining', '대기 중');

    $('progress').value = 0;
  }

  text(
    'staStatus',
    w.staConnected ? '연결됨' : '연결 안 됨'
  );

  text('staIp', w.staIp);

  text(
    'apStatus',
    w.apEnabled ? '활성' : '시작 대기 중'
  );

  text('apIp', w.apIp);

  text(
    'rssi',
    w.staConnected && w.rssi != null
      ? w.rssi + ' dBm'
      : '—'
  );

  text(
    'uptime',
    sys.uptime != null
      ? sys.uptime + '초'
      : '—'
  );

  text(
    'updated',
    '마지막 갱신: ' + new Date().toLocaleTimeString()
  );

  controls();
}


// SSE 상태가 도착하면 이전 REST 조회 결과는 폐기한다.
let stream = null, live = false, generation = 0, retryTimer, watchdog;
let uptimeBase = null, previousConfig, previousScan, scanTimer, scanDeadline = 0;

function acceptStatus(status) {
  render(status);
  uptimeBase = performance.now() - status.system.uptime * 1000;
  if (previousConfig !== undefined && previousConfig !== status.configRevision &&
      !busy && activeTab !== 'home') {
    notify('장치 설정이 변경됐습니다. 탭을 다시 열어 최신 설정을 확인하세요.');
  }
  if (scanDeadline && previousScan !== status.scanRevision) scheduleScan(0);
  previousConfig = status.configRevision;
  previousScan = status.scanRevision;
}

async function poll() {
  if (polling || busy || stopping || live) return;
  polling = true;
  const ticket = generation;
  try {
    const status = await api('/status');
    if (generation === ticket) acceptStatus(status);
  } catch {
    if (generation === ticket) disconnected();
  } finally {
    polling = false;
  }
}

function fallback() {
  clearTimeout(watchdog);
  stream?.close();
  stream = null;
  live = false;
  ++generation;
  void poll();
  clearTimeout(retryTimer);
  retryTimer = setTimeout(connectEvents, 15000);
}

function connectEvents() {
  if (!window.EventSource || stream) return;
  const source = stream = new EventSource('/api/events');
  watchdog = setTimeout(fallback, 35000);
  source.onerror = () => {
    if (source === stream) fallback();
  };
  function receive(event) {
    if (source !== stream) return;
    try {
      ++generation;
      live = true;
      acceptStatus(JSON.parse(event.data));
      clearTimeout(watchdog);
      watchdog = setTimeout(fallback, 35000);
    } catch {
      fallback();
    }
  }
  for (const type of ['snapshot', 'relay', 'wifi', 'configChanged', 'scanComplete', 'heartbeat']) {
    source.addEventListener(type, receive);
  }
}

setInterval(() => {
  if (!live) void poll();
}, 5000);

setInterval(() => {
  if (online && uptimeBase !== null) {
    text('uptime', Math.floor((performance.now() - uptimeBase) / 1000) + '초');
  }
}, 1000);


// 인칭 모드 남은 시간 표시
setInterval(() => {
  if (!sample) {
    return;
  }

  const left = Math.max(
    0,
    sample.remaining - (performance.now() - sample.at)
  );

  text(
    'remaining',
    left > 0
      ? (left / 1000).toFixed(2) + '초 남음'
      : '해제 확인 중'
  );

  $('progress').value = Math.min(
    1,
    left / sample.duration
  );
}, 100);


// 공통 작업 처리
async function action(fn, refresh = true) {
  if (busy || stopping || !online) {
    return;
  }

  ++generation;
  busy = true;

  controls();

  try {
    await fn();
  } catch (e) {
    notify('요청 실패: ' + e.message);
  } finally {
    busy = false;

    controls();

    if (refresh) {
      await poll();
    }
  }
}


// 릴레이 ON / OFF
$('on').onclick = () => action(async () => {
  starting = api('/relay', 'POST', { state: true });
  try {
    await starting;
  } finally {
    starting = false;
  }
});

// Accept OFF even during unrelated requests. Preserve order with our own ON.
$('off').onclick = async () => {
  if (!online || stopping) return;
  stopping = true;
  ++generation;
  controls();
  try {
    if (starting) await starting.catch(() => {});
    await api('/relay', 'POST', { state: false });
  } catch (e) {
    notify('OFF 요청 실패: ' + e.message);
  } finally {
    stopping = false;
    controls();
    await poll();
  }
};


// 설정 입력 필드 상태 동기화
function syncFields() {
  $('duration').disabled = !$('inch').checked;
  $('trigger').disabled = !$('inch').checked;
  $('boot').disabled = $('inch').checked;

  text(
    'bootHint',
    $('inch').checked
      ? '인칭 모드에서는 부팅 시 OFF가 적용됩니다.'
      : ''
  );

  $('staticFields').hidden = $('dhcp').checked;

  for (const el of $('staticFields').querySelectorAll('input')) {
    el.disabled = $('dhcp').checked;
  }
}


// 설정값 입력 필드에 반영
function fill(c) {
  const r = c.relay || {},
    i = r.inching || {},
    w = c.wifi || {},
    s = w.sta || {},
    a = w.ap || {},
    d = c.device || {};

  // 릴레이 설정
  $('inch').checked = !!i.enabled;
  $('duration').value = (i.durationMs ?? 1000) / 1000;
  $('trigger').value = i.retriggerPolicy || 'restart';
  $('boot').value = r.bootMode || 'OFF';

  // STA 설정
  $('ssid').value = s.ssid || '';
  $('staPass').value = '';
  $('dhcp').checked = s.dhcp !== false;

  for (const k of ['ip', 'subnet', 'gateway', 'dns']) {
    $(k).value = s[k] || '';
  }

  $('hostname').value = d.hostname || '';

  // AP 설정
  $('apSsid').value = a.ssid || '';
  $('apPass').value = '';
  $('apAddress').value = a.ip || '192.168.4.1';
  $('maxClients').value = a.maxClients || 4;

  // 장치 설정
  $('deviceName').value = d.name || '';

  syncFields();
  captureAll();
}


// 설정 불러오기
async function loadConfig() {
  config = await api('/config');

  fill(config);
  controls();
}


// 작업 확인 대화상자
async function confirmAction(message) {
  text('confirmText', message);

  const d = $('confirm');

  d.showModal();

  return new Promise(resolve => {
    d.addEventListener(
      'close',
      () => resolve(d.returnValue === 'ok'),
      { once: true }
    );
  });
}


// 탭별 설정 필드 목록
const fields = {
  relay: [
    'inch',
    'duration',
    'trigger',
    'boot'
  ],

  network: [
    'ssid',
    'staPass',
    'dhcp',
    'ip',
    'subnet',
    'gateway',
    'dns',
    'hostname',
    'apSsid',
    'apPass',
    'apAddress',
    'maxClients'
  ],

  system: [
    'deviceName'
  ]
};

const snapshots = {};

let activeTab = 'home',
  switching = false;


// 설정 상태 스냅샷 생성
function snapshot(tab) {
  return JSON.stringify(
    (fields[tab] || []).map(id => {
      const el = $(id);

      return el.type === 'checkbox'
        ? el.checked
        : el.type === 'number' &&
          el.value !== '' &&
          Number.isFinite(el.valueAsNumber)
          ? el.valueAsNumber
          : el.value;
    })
  );
}


// 현재 탭 설정 상태 저장
function capture(tab) {
  snapshots[tab] = snapshot(tab);
}


// 모든 탭 설정 상태 저장
function captureAll() {
  for (const tab of Object.keys(fields)) {
    capture(tab);
  }
}


// 설정 변경 여부 확인
function hasChanges(tab) {
  return Object.prototype.hasOwnProperty.call(snapshots, tab) &&
    snapshot(tab) !== snapshots[tab];
}


// 이전 설정 상태 복원
function restoreTab(tab) {
  if (!Object.prototype.hasOwnProperty.call(snapshots, tab)) {
    return;
  }

  const values = JSON.parse(snapshots[tab]);

  fields[tab].forEach((id, i) => {
    const el = $(id);

    if (el.type === 'checkbox') {
      el.checked = values[i];
    } else {
      el.value = values[i];
    }
  });

  syncFields();
}


// 설정 입력 이벤트 등록
for (const f of ['relayForm', 'networkForm']) {
  $(f).addEventListener('input', syncFields);
}


// 탭 전환 처리
for (const b of document.querySelectorAll('[data-tab]')) {
  b.onclick = async () => {
    const next = b.dataset.tab;

    if (next === activeTab || switching || busy) {
      return;
    }

    switching = true;

    try {
      // 저장하지 않은 변경사항 확인
      if (hasChanges(activeTab)) {
        if (!await confirmAction(
          '저장하지 않은 변경사항을 취소할까요?'
        )) {
          return;
        }

        restoreTab(activeTab);
      }

      // 메뉴 선택 상태 변경
      for (const t of document.querySelectorAll('[data-tab]')) {
        t.setAttribute(
          'aria-selected',
          String(t === b)
        );
      }

      // 선택된 화면 표시
      for (const section of document.querySelectorAll('main>section')) {
        section.hidden = section.id !== next;
      }

      activeTab = next;

      capture(next);

      const panel = $(next);

      panel.inert = true;

      if (next !== 'home') {
        try {
          await loadConfig();

          // 시스템 정보 조회
          if (next === 'system') {
            const info = await api('/system/info');

            $('info').replaceChildren();

            for (const [k, v] of Object.entries(info)) {
              if (typeof v === 'object') {
                continue;
              }

              const dt = document.createElement('dt'),
                dd = document.createElement('dd');

              dt.textContent = k;
              dd.textContent = String(v);

              $('info').append(dt, dd);
            }
          }
        } catch (e) {
          notify('조회 실패: ' + e.message);
        }
      }
    } finally {
      $(activeTab).inert = false;

      switching = false;

      controls();
    }
  };
}


// 설정 취소 버튼
for (const b of document.querySelectorAll('.cancel')) {
  b.onclick = () => restoreTab(activeTab);
}


// 공통 설정 저장
async function save(patch) {
  await api('/config', 'PUT', patch);

  capture(activeTab);

  await loadConfig();

  notify('설정 저장 완료');
}


// 릴레이 설정 저장
$('relayForm').onsubmit = e => {
  e.preventDefault();

  action(() => save({
    relay: {
      bootMode: $('inch').checked
        ? 'OFF'
        : $('boot').value,

      inching: {
        enabled: $('inch').checked,

        durationMs: Math.round(
          Number($('duration').value) * 1000
        ),

        retriggerPolicy: $('trigger').value
      }
    }
  }));
};


// IP 주소 유효성 검사
const validIp = v =>
  /^\d{1,3}(\.\d{1,3}){3}$/.test(v) &&
  v.split('.').every(x => Number(x) <= 255);


// 네트워크 설정 저장
$('networkForm').onsubmit = async e => {
  e.preventDefault();

  const sta = {
    ssid: $('ssid').value,
    dhcp: $('dhcp').checked
  };

  const ap = {
    ssid: $('apSsid').value,
    ip: $('apAddress').value,
    maxClients: Number($('maxClients').value)
  };

  // 고정 IP 설정 검사
  if (!sta.dhcp) {
    for (const k of ['ip', 'subnet', 'gateway', 'dns']) {
      sta[k] = $(k).value;

      if (!validIp(sta[k])) {
        return notify(k + ' 주소 오류');
      }
    }
  }

  // AP IP 주소 검사
  if (!validIp(ap.ip)) {
    return notify('AP IP 주소 오류');
  }

  // 비밀번호가 입력된 경우에만 변경
  if ($('staPass').value) {
    sta.password = $('staPass').value;
  }

  if ($('apPass').value) {
    ap.password = $('apPass').value;
  }

  // 네트워크 변경 확인
  if (!await confirmAction(
    '네트워크 변경으로 연결이 끊길 수 있습니다. AP 주소: ' +
    ap.ip +
    ' · 적용할까요?'
  )) {
    return;
  }

  action(async () => {
    await api('/config', 'PUT', {
      wifi: {
        sta,
        ap
      },

      device: {
        hostname: $('hostname').value
      }
    });

    $('staPass').value = '';
    $('apPass').value = '';

    capture('network');

    notify('저장 응답 수신. 필요하면 새 IP로 재접속하세요.');
  });
};


// Wi-Fi 네트워크 검색
// SSE 완료 이벤트가 누락되거나 REST 모드인 경우에도 검색 결과를 회수한다.
function scheduleScan(delay) {
  clearTimeout(scanTimer);
  scanTimer = setTimeout(() => refreshScan().catch(e => {
    scanDeadline = 0;
    notify('검색 실패: ' + e.message);
  }), delay);
}

async function refreshScan() {
  const result = await api('/wifi/scan');
  if (result.scanning) {
    if (performance.now() < scanDeadline) return scheduleScan(2000);
    scanDeadline = 0;
    return notify('검색 시간이 초과되었습니다.');
  }
  clearTimeout(scanTimer);
  scanDeadline = 0;


  $('networks').replaceChildren();

  for (const n of result.networks || []) {
    const b = document.createElement('button');

    b.type = 'button';
    b.className = 'secondary';
    b.textContent = n.ssid + ' · ' + n.rssi + ' dBm';

    b.onclick = () => {
      $('ssid').value = n.ssid;
    };

    $('networks').append(b);
  }

  if (!result.networks?.length) {
    notify('검색 결과 없음');
  }
}

$('scan').onclick = () => action(async () => {
  clearTimeout(scanTimer);
  scanDeadline = performance.now() + 15000;
  await refreshScan();
});


// 장치 이름 저장
$('saveName').onclick = () => action(() => save({
  device: {
    name: $('deviceName').value
  }
}));


// HTTP 관리자 비밀번호 변경
$('adminPasswordForm').onsubmit = event => {
  event.preventDefault();

  const form = event.currentTarget,
    currentPassword = $('currentAdminPassword').value,
    newPassword = $('newAdminPassword').value;

  if (!/^[!-~]{4,32}$/.test(newPassword)) {
    return notify('새 비밀번호는 공백 없이 영문, 숫자, 기호를 사용해 4~32자로 입력하세요.');
  }

  if (newPassword !== $('confirmAdminPassword').value) {
    return notify('새 비밀번호와 확인 값이 일치하지 않습니다.');
  }

  if (newPassword === currentPassword) {
    return notify('현재 비밀번호와 다른 값을 입력하세요.');
  }

  action(async () => {
    try {
      await api('/system/admin-password', 'PUT', { currentPassword, newPassword });
    } catch (e) {
      if (e.status === 422) {
        $('currentAdminPassword').value = '';
        $('currentAdminPassword').focus();
        return notify('현재 HTTP 관리자 비밀번호가 올바르지 않습니다.');
      }
      throw e;
    }

    form.reset();
    window.location.reload();
  }, false);
};


// 설정 백업
$('backup').onclick = () => action(async () => {
  const c = await api('/config');

  // 민감정보 제거
  function redact(o) {
    for (const k of Object.keys(o)) {
      if (/pass|secret|token|hash|credential/i.test(k)) {
        delete o[k];
      } else if (o[k] && typeof o[k] === 'object') {
        redact(o[k]);
      }
    }
  }

  redact(c);

  const url = URL.createObjectURL(
    new Blob(
      [JSON.stringify(c, null, 2)],
      { type: 'application/json' }
    )
  );

  const a = document.createElement('a');

  a.href = url;
  a.download = 'relay-config.json';

  a.click();

  setTimeout(
    () => URL.revokeObjectURL(url),
    1000
  );
});


// 설정 복원
$('restore').onclick = async () => {
  const f = $('restoreFile').files[0];

  if (!f || f.size > 4096) {
    return notify('4KB 이하 JSON 파일을 선택하세요.');
  }

  if (await confirmAction(
    '설정을 복원할까요? 네트워크가 변경될 수 있습니다.'
  )) {
    action(async () => {
      const c = JSON.parse(await f.text());

      if (!c || Array.isArray(c) || typeof c !== 'object') {
        throw Error('잘못된 설정');
      }

      await api('/config', 'PUT', c);

      notify('복원 응답 수신');
    });
  }
};


// 재부팅 및 공장 초기화
for (const [id, path, msg] of [
  [
    'reboot',
    '/system/reboot',
    '재부팅할까요?'
  ],
  [
    'reset',
    '/system/reset',
    '모든 사용자 설정을 초기화할까요?'
  ]
]) {
  $(id).onclick = async () => {
    if (await confirmAction(msg)) {
      action(async () => {
        await api(path, 'POST', {});

        config = null;

        captureAll();
        disconnected();

        notify('요청 접수. 장치 재접속을 기다려 주세요.');
      });
    }
  };
}


// 초기화
initializeTheme();
syncFields();
captureAll();
controls();
connectEvents();
poll();
