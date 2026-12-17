# Полоса на экране в неблокирующем режиме composer: EBUSY от выключенной плоскости

## Кратко

В неблокирующем режиме (`persist.oneir.composer.nonblock=1`) composer каждый кадр добавлял в атомарный
коммит выключение всех незанятых плоскостей pipe, в том числе давно выключенной overlay-плоскости
`plane 2A`. i915 завершает служебный («фиктивный») коммит такой плоскости уже после события смены кадра,
поэтому следующий неблокирующий коммит иногда получал `EBUSY`. Если три повтора не помогали, кадр не
выводился, release fence слоёв не обновлялись, и render_service получал старый, уже сработавший fence. RS
сразу начинал перерисовывать буфер FrameBuffer, который ещё был на экране: сначала `Clear` тёмным, потом
слой. Дисплей успевал вывести недорисованный буфер — по экрану сверху вниз ползла широкая тёмная полоса со
ступенькой на уровне курсора.

Исправление: выключать в коммите только плоскости, которые composer сам включал, а если неблокирующий
коммит всё же вернул `EBUSY` после повторов — выполнить его блокирующим.

## Симптом

- Только в неблокирующем режиме. В блокирующем (`nonblock=0`) полосы нет.
- Только при частичной перерисовке RS (`rosen.uni.partialrender.enabled` 2…5, по умолчанию 4). При 0 и 1
  полосы нет.
- Видна при движении мыши. Частота зависит от тайминга: сразу после перезагрузки стенда реже, при высокой
  нагрузке чаще.
- Не зависит от FBC, PSR (панель его не поддерживает), аппаратного курсора (`rosen.hardCursor.enabled`) и
  частоты GPU.


## Как нашли

### Что исключено

| Проверка | Результат |
|---|---|
| FBC выключен (`i915_params/enable_fbc`) | полоса есть |
| Аппаратный курсор выключен | полоса есть |
| Частота GPU зафиксирована на 300 МГц | полоса не стала чаще (не гонка отрисовки GPU) |
| Ожидание release fence на CPU в RS вместо семафора | маркер ожидания не сработал ни разу, полоса есть |
| Путь display_gfx (`HdiGfxComposition`) | в трассах не вызывается |
| `display_buffer` (линейные DUMB-буферы, mmap) | за кадр не используется |
| Mesa ANV + интеграция OHOS: тест `oneir/tests/graphics/vk_partial_probe` | acquire fence от `vkQueueSignalReleaseImageOHOS` срабатывает после окончания работы GPU; частичная перерисовка с `LOAD/STORE` не портит буфер вне `renderArea` |
| lldb на render_service | очередь FrameBuffer из трёх буферов и release fence в RS устроены правильно; отладчик тормозит RS примерно в 100 раз, гонку им не поймать |

### Проверка в composer (`scancheck`)

В `HdiDrmComposition` временно добавили учёт: для каждого выведенного кадра (`mScanout`) запоминались
ключи dma-buf его плоскостей (устройство + inode), номер и время коммита. Перед каждым коммитом, после
`RetireScanout()`, новый буфер искали среди кадров, которые ещё не сменились на экране. Плюс записи о
неудачном коммите и коммите без OUT_FENCE. Патч: `oneir_scanout_check.py`.

За 13 минут вращения мыши (около 12 600 кадров):

```
drmModeAtomicCommit busy, retry 1                      — 333 раза
oneir: SCANOUT-COMMIT-FAILED                           — 22 раза
oneir: SCANOUT-REUSE                                   — 23 раза, каждый сразу после неудачного коммита
oneir: SCANOUT-NO-OUTFENCE                             — 0
```

Пример цепочки:

```
18:13:00.966 drmModeAtomicCommit busy, retry 2
18:13:00.967 drmModeAtomicCommit busy, retry 3
18:13:00.969 oneir: SCANOUT-COMMIT-FAILED frame 11444: release fences stay old
18:13:00.969 drmModeAtomicCommit failed -16 errno 16
18:13:00.983 oneir: SCANOUT-REUSE #16: frame 11445 client buf 800000003 fb 96 was in frame 11443
             (fb 113, 47182 us ago, position 0 of 2 older), its OUT_FENCE 1, next OUT_FENCE 0
```

Кадр 11443 ещё на экране (его OUT_FENCE сработал, OUT_FENCE следующего — нет), а RS уже прислал его буфер
перерисованным.

### Откуда EBUSY

Отладочный журнал DRM (`echo 0x10 > /sys/module/drm/parameters/debug` на 3 секунды, затем `dmesg`):

```
[drm:drm_atomic_nonblocking_commit] committing 00000000fd4bddb8 nonblocking
[drm:drm_atomic_helper_setup_commit] [PLANE:39:plane 2A] busy with a previous commit
```

Плоскости pipe A: `PLANE:31 plane 1A` (основная, на ней клиентский буфер), `PLANE:39 plane 2A`
(overlay, не используется), `PLANE:47 cursor A`.

## Причина

1. `RemoveUnusePlane()` в каждом кадре добавляла `FB_ID=0, CRTC_ID=0` для всех плоскостей pipe, не
   занятых в этом кадре, даже если они уже выключены.
2. Плоскость без CRTC в атомарном состоянии получает «фиктивный» коммит (`state->fake_commit`). Его
   `flip_done` завершается в `drm_atomic_helper_commit_hw_done()`.
3. В i915 `intel_atomic_commit_tail()` вызывает `drm_atomic_helper_commit_hw_done()` после
   `drm_atomic_helper_wait_for_flip_done()` и обработки после обновления плоскостей, то есть уже после
   отправки события смены кадра.
4. Composer в неблокирующем режиме ждёт событие смены кадра (`FlipTracker`) и сразу отправляет следующий
   коммит. `drm_atomic_helper_setup_commit()` видит у `plane 2A` незавершённый `flip_done` предыдущего
   коммита и для неблокирующего коммита возвращает `-EBUSY`.
5. Повторы через 1 мс обычно проходили, но иногда все три получали `EBUSY`. `Apply()` возвращала ошибку,
   кадр не выводился, и `SetReleaseFence()` для слоёв не вызывался.
6. RS отдавал прежний буфер FrameBuffer в очередь со старым, уже сработавшим fence и в следующем кадре
   сразу перерисовывал его, хотя этот буфер всё ещё сканировался дисплеем.

Почему частичная перерисовка влияет: с ней UniRender быстрее, кадры идут плотнее, и следующий коммит чаще
приходит в узкое окно между событием смены кадра и `hw_done`. Почему блокирующий режим не страдает:
блокирующий коммит в `setup_commit` не получает `EBUSY`, а ждёт предыдущий.


## Исправление

### 1. Выключать только плоскости, которые composer включал

```cpp
// hdi_drm_composition.h
std::set<uint32_t> mEnabledPlanes;  // плоскости, включённые composer'ом (их и выключать)

// Init(): состояние плоскостей после загрузки неизвестно — первый кадр выключит все незанятые
mEnabledPlanes.clear();
for (const auto &p : mPlanes) {
    mEnabledPlanes.insert(p->GetId());
}

// RemoveUnusePlane()
if (!used) {
    if (mEnabledPlanes.erase(drmPlane->GetId()) == 0) {
        continue;  // уже выключена — в коммит не добавлять
    }
    drmModeAtomicAddProperty(pset, drmPlane->GetId(), drmPlane->GetPropFbId(), 0);
    drmModeAtomicAddProperty(pset, drmPlane->GetId(), drmPlane->GetPropCrtcId(), 0);
    drmPlane->UnBindPipe();
}

// FindPlaneAndApply(): успешно назначенная плоскость — insert, не удалось назначить — erase
```

### 2. Подстраховка: `EBUSY` после повторов — блокирующий коммит

```cpp
if (ret != 0 && errno == EBUSY && nonblock) {
    DISPLAY_LOGW("drmModeAtomicCommit busy after %{public}d retries, blocking commit", EBUSY_RETRIES);
    FlipTracker::Instance().ClearPending(crtcId);  // у блокирующего коммита события не будет
    ret = drmModeAtomicCommit(drmFd, atomicReqPtr.Get(),
        flags & ~(DRM_MODE_ATOMIC_NONBLOCK | DRM_MODE_PAGE_FLIP_EVENT), nullptr);
}
```

Кадр нельзя пропускать: без коммита release fence слоёв остаются старыми. Блокирующий коммит ждёт
предыдущий, а не отказывает.

## Проверка

Те же условия (неблокирующий режим, частичная перерисовка по умолчанию, вращение мыши), 10 минут:

| Счётчик | До | После |
|---|---|---|
| Повтор коммита из-за EBUSY | 333 за 13 мин | 0 |
| Неудачный коммит (`SCANOUT-COMMIT-FAILED`) | 22 | 0 |
| Блокирующий коммит-подстраховка | — | 0 |
| RS прислал буфер, ещё бывший на экране (`SCANOUT-REUSE`) | 23 | 0 |
| Коммит без OUT_FENCE | 0 | 0 |
| `busy with a previous commit` в `drm.debug` за 3 с | 13 | 0 (130 коммитов) |

Сводка проверки после исправления: `oneir: scanout check: frames 35400, reuse 0, no out fence 0`.

## Как перепроверить при похожих симптомах

1. Повторы и неудачные коммиты composer:
   ```sh
   hilog -T DISP | grep -E "busy|AtomicCommit failed|blocking commit"
   ```
   `blocking commit` в журнале значит, что основная причина вернулась (подстраховка сработала).
2. Причина `EBUSY` в ядре:
   ```sh
   dmesg -c >/dev/null; echo 0x10 > /sys/module/drm/parameters/debug; sleep 3
   echo 0 > /sys/module/drm/parameters/debug; dmesg | grep -i busy
   ```
   Строка `[PLANE:N:...] busy with a previous commit` или `[CRTC:N:...] busy` указывает, какой объект
   задерживает коммит.

