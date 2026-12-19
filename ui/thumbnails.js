(function () {
    'use strict';

    window.App = window.App || {};

    const storyboardCache = new Map();
    const exactCache = new Map();
    const attemptedSlots = new Set();

    const MAX_CACHE_BYTES = 56 * 1024 * 1024;
    const MAX_STORYBOARD_SLOTS = 130;
    const MAX_EXACT_ENTRIES = 160;

    const DISPATCH_INTERVAL_MS = 42;
    const SETTLE_DEBOUNCE_MS = 180;
    const EXACT_TOLERANCE_SEC = 0.14;
    const SETTLE_REFINE_THRESHOLD_SEC = 0.25;
    const IN_FLIGHT_DEDUPE_MS = 450;

    let totalCacheBytes = 0;
    let currentMediaGen = 0;
    let latestReqId = 0;
    let isHoverActive = false;

    let currentDisplayedTime = -1;
    let lastDrawnImg = null;
    let pendingPaintEntry = null;
    let paintRafId = null;

    let inFlightSlot = -1;
    let inFlightTimestamp = 0;
    let inFlightPrefetchSlot = -1;
    let inFlightPrefetchTs = 0;

    let settleTimeout = null;
    let prefetchTimeout = null;
    let throttleTimer = null;

    let lastDispatchTimestamp = 0;
    let pendingTargetTime = -1;
    let pendingTargetSlot = -1;

    let lastClientX = -1;
    let lastVelocityTime = 0;
    let currentVelocity = 0;
    let scrubDirection = 1;
    let currentAspect = 0;
    let lastFullscreenState = false;
    let canvasCtx = null;

    function getSlotStep(duration) {
        if (!duration || duration <= 0) return 1.0;
        return Math.max(1.0, duration / 120);
    }

    function getTotalSlots(duration) {
        if (!duration || duration <= 0) return 120;
        const step = getSlotStep(duration);
        return Math.max(10, Math.min(120, Math.ceil(duration / step)));
    }

    function getSlotForTime(time, duration) {
        if (!duration || duration <= 0) return 0;
        const total = getTotalSlots(duration);
        const ratio = Math.max(0, Math.min(0.999999, time / duration));
        return Math.floor(ratio * total);
    }

    function getTimeForSlot(slot, duration) {
        const total = getTotalSlots(duration);
        const step = duration / total;
        const maxSeek = Math.max(0, duration - 0.15);
        return Math.min(maxSeek, Math.max(0, (slot + 0.5) * step));
    }

    function getCanvasContext() {
        const el = App.Elements;
        if (!el || !el.thumbCanvas) return null;
        if (!canvasCtx) {
            canvasCtx = el.thumbCanvas.getContext('2d');
        }
        return canvasCtx;
    }

    function touchLru(map, key, entry) {
        map.delete(key);
        map.set(key, entry);
    }

    function deleteFromMap(map, key) {
        const existing = map.get(key);
        if (existing) {
            totalCacheBytes = Math.max(0, totalCacheBytes - existing.bytes);
            map.delete(key);
        }
    }

    function storeInMap(map, key, entry, maxEntries) {
        deleteFromMap(map, key);
        map.set(key, entry);
        totalCacheBytes += entry.bytes;
        while (map.size > maxEntries) {
            const oldestKey = map.keys().next().value;
            deleteFromMap(map, oldestKey);
        }
        enforceByteBudget();
    }

    function enforceByteBudget() {
        while (totalCacheBytes > MAX_CACHE_BYTES) {
            if (exactCache.size > 0) {
                const oldestKey = exactCache.keys().next().value;
                deleteFromMap(exactCache, oldestKey);
            } else if (storyboardCache.size > 20) {
                const oldestKey = storyboardCache.keys().next().value;
                deleteFromMap(storyboardCache, oldestKey);
            } else {
                break;
            }
        }
    }

    function findBestCachedFrame(hoverTime, duration) {
        const exactKey = Math.round(hoverTime * 10);
        for (let offset = 0; offset <= 1; offset++) {
            const keys = offset === 0 ? [exactKey] : [exactKey - 1, exactKey + 1];
            for (const k of keys) {
                const hit = exactCache.get(k);
                if (hit && Math.abs(hit.time - hoverTime) <= EXACT_TOLERANCE_SEC) {
                    touchLru(exactCache, k, hit);
                    return { entry: hit, match: 'exact' };
                }
            }
        }

        const slotStep = duration / getTotalSlots(duration);
        const hoverSlot = getSlotForTime(hoverTime, duration);
        const slotHit = storyboardCache.get(hoverSlot);
        if (slotHit && Math.abs(slotHit.time - hoverTime) <= Math.max(slotStep * 1.15, 0.4)) {
            touchLru(storyboardCache, hoverSlot, slotHit);
            return { entry: slotHit, match: Math.abs(slotHit.time - hoverTime) <= EXACT_TOLERANCE_SEC ? 'exact' : 'slot' };
        }

        let bestEntry = null;
        let bestDelta = Infinity;

        for (const entry of storyboardCache.values()) {
            const d = Math.abs(entry.time - hoverTime);
            if (d < bestDelta) {
                bestDelta = d;
                bestEntry = entry;
            }
        }

        for (const entry of exactCache.values()) {
            const d = Math.abs(entry.time - hoverTime);
            if (d < bestDelta) {
                bestDelta = d;
                bestEntry = entry;
            }
        }

        if (!bestEntry) return null;
        if (bestDelta <= EXACT_TOLERANCE_SEC) {
            return { entry: bestEntry, match: 'exact' };
        }
        if (bestDelta <= Math.max(slotStep * 0.85, 0.35)) {
            return { entry: bestEntry, match: 'slot' };
        }
        return { entry: bestEntry, match: 'fallback' };
    }

    function updateAspectRatio(dar, width, height) {
        const el = App.Elements;
        if (!el || !el.thumbContainer) return;

        const aspect = (dar && Number.isFinite(dar) && dar > 0.05 && dar < 10) ? dar : (width / Math.max(1, height));
        if (!Number.isFinite(aspect) || aspect <= 0) return;

        const isFullscreen = document.body.classList.contains('fullscreen');
        if (Math.abs(aspect - currentAspect) > 0.02 || isFullscreen !== lastFullscreenState) {
            currentAspect = aspect;
            lastFullscreenState = isFullscreen;
            let targetW, targetH;

            if (aspect >= 1.6) {
                targetW = isFullscreen ? 248 : 224;
                targetH = Math.max(82, Math.min(isFullscreen ? 148 : 134, Math.round(targetW / aspect)));
            } else if (aspect >= 1.0) {
                targetH = isFullscreen ? 142 : 128;
                targetW = Math.max(128, Math.min(isFullscreen ? 248 : 224, Math.round(targetH * aspect)));
            } else {
                targetH = isFullscreen ? 162 : 146;
                targetW = Math.max(84, Math.min(180, Math.round(targetH * aspect)));
            }

            el.thumbContainer.style.width = `${targetW}px`;
            el.thumbContainer.style.height = `${targetH}px`;

            if (App.Timeline && typeof App.Timeline.refreshTooltipClamping === 'function') {
                App.Timeline.refreshTooltipClamping();
            }
        }
    }

    function flushCanvasPaint() {
        paintRafId = null;
        const entry = pendingPaintEntry;
        pendingPaintEntry = null;
        if (!entry) return;
        commitDrawFrame(entry);
    }

    function commitDrawFrame(entry) {
        const el = App.Elements;
        const state = App.State;
        if (!el || !el.thumbCanvas || !entry || !entry.img) return;
        if (!entry.img.complete || !entry.img.naturalWidth) return;

        const ctx = getCanvasContext();
        if (!ctx) return;

        const iw = entry.img.naturalWidth || entry.width || 320;
        const ih = entry.img.naturalHeight || entry.height || 180;

        updateAspectRatio(entry.dar, iw, ih);

        if (lastDrawnImg !== entry.img) {
            const canvas = el.thumbCanvas;
            if (canvas.width !== iw || canvas.height !== ih) {
                canvas.width = iw;
                canvas.height = ih;
            }
            ctx.imageSmoothingEnabled = true;
            ctx.imageSmoothingQuality = 'high';
            ctx.drawImage(entry.img, 0, 0, iw, ih);
            lastDrawnImg = entry.img;
        }

        currentDisplayedTime = entry.time;
        state.lastDisplayedThumbTime = entry.time;

        if (el.thumbContainer) {
            el.thumbContainer.classList.add('has-frame');
            el.thumbContainer.classList.remove('loading-frame');
        }
    }

    function drawFrame(entry, sync = false) {
        if (!entry || !entry.img) return;
        if (sync) {
            if (paintRafId) {
                cancelAnimationFrame(paintRafId);
                paintRafId = null;
            }
            pendingPaintEntry = null;
            commitDrawFrame(entry);
            return;
        }
        pendingPaintEntry = entry;
        if (!paintRafId) {
            paintRafId = requestAnimationFrame(flushCanvasPaint);
        }
    }

    function dispatchThumbnailRequest(time, exact, slotIndex) {
        latestReqId++;
        if (!exact && slotIndex !== undefined && slotIndex >= 0) {
            inFlightSlot = slotIndex;
            inFlightTimestamp = performance.now();
        }
        window.mpvAPI.requestThumbnail(time, exact, latestReqId, currentMediaGen);
    }

    function scheduleDispatch(time, slotIndex) {
        const now = performance.now();
        if (slotIndex === inFlightSlot && (now - inFlightTimestamp) < IN_FLIGHT_DEDUPE_MS) {
            return;
        }

        pendingTargetTime = time;
        pendingTargetSlot = slotIndex;
        const elapsed = now - lastDispatchTimestamp;

        if (elapsed >= DISPATCH_INTERVAL_MS) {
            if (throttleTimer) {
                clearTimeout(throttleTimer);
                throttleTimer = null;
            }
            lastDispatchTimestamp = now;
            dispatchThumbnailRequest(time, false, slotIndex);
        } else if (!throttleTimer) {
            throttleTimer = setTimeout(() => {
                throttleTimer = null;
                const ts = performance.now();
                lastDispatchTimestamp = ts;
                if (pendingTargetTime >= 0 && isHoverActive) {
                    if (pendingTargetSlot !== inFlightSlot || (ts - inFlightTimestamp) >= IN_FLIGHT_DEDUPE_MS) {
                        dispatchThumbnailRequest(pendingTargetTime, false, pendingTargetSlot);
                    }
                }
            }, DISPATCH_INTERVAL_MS - elapsed);
        }
    }

    function scheduleSettleExact(duration) {
        clearTimeout(settleTimeout);
        settleTimeout = setTimeout(() => {
            const state = App.State;
            if (!isHoverActive || state.currentHoverSec < 0 || state.isAudioMode) return;
            if (currentVelocity > 55) {
                scheduleSettleExact(duration);
                return;
            }
            const target = state.currentHoverSec;
            if (currentDisplayedTime >= 0 && Math.abs(currentDisplayedTime - target) <= SETTLE_REFINE_THRESHOLD_SEC) {
                return;
            }
            const exactKey = Math.round(target * 10);
            const hit = exactCache.get(exactKey);
            if (hit && Math.abs(hit.time - target) <= EXACT_TOLERANCE_SEC) {
                drawFrame(hit, false);
                return;
            }
            if (duration > 0) {
                dispatchThumbnailRequest(target, true, -1);
            }
        }, SETTLE_DEBOUNCE_MS);
    }

    function triggerNextPrefetch(baseSlot, duration) {
        if (!isHoverActive || duration <= 0) return;
        const now = performance.now();
        if (inFlightPrefetchSlot >= 0 && (now - inFlightPrefetchTs) < 500) return;

        const total = getTotalSlots(duration);
        const dir = scrubDirection;
        const steps = [dir, dir * 2, dir * 3, -dir];
        for (const step of steps) {
            const targetSlot = baseSlot + step;
            if (targetSlot >= 0 && targetSlot < total &&
                targetSlot !== inFlightSlot &&
                !storyboardCache.has(targetSlot) &&
                !attemptedSlots.has(targetSlot)) {
                inFlightPrefetchSlot = targetSlot;
                inFlightPrefetchTs = now;
                const time = getTimeForSlot(targetSlot, duration);
                window.mpvAPI.requestPrefetchThumbnail(time, currentMediaGen);
                break;
            }
        }
    }

    function schedulePrefetch(slotIndex, duration) {
        clearTimeout(prefetchTimeout);
        prefetchTimeout = setTimeout(() => {
            triggerNextPrefetch(slotIndex, duration);
        }, 30);
    }

    function setHoverActive(active) {
        if (isHoverActive !== active) {
            isHoverActive = active;
            if (window.mpvAPI && typeof window.mpvAPI.setThumbnailHoverActive === 'function') {
                window.mpvAPI.setThumbnailHoverActive(active);
            }
        }
    }

    App.Thumbnails = {
        init() {
            const el = App.Elements;
            const state = App.State;

            window.mpvAPI.onThumbnailRaw((frame) => {
                if (!frame || !frame.url || !frame.width || !frame.height) return;
                if (currentMediaGen > 0 && frame.mediaGen && frame.mediaGen !== currentMediaGen) return;
                if (!frame.mediaGen && currentMediaGen > 0) return;

                if (frame.mediaGen && currentMediaGen === 0) {
                    currentMediaGen = frame.mediaGen;
                }

                const capturedGen = currentMediaGen;
                const actualTime = Number(frame.time);
                const reqTime = Number(frame.requestedTime);
                const duration = (state.mediaDuration && state.mediaDuration > 0) ? state.mediaDuration : (Number(frame.duration) || 0);
                if (!Number.isFinite(actualTime) || actualTime < 0) return;

                const expectedBytes = frame.width * frame.height * 4;
                const img = new Image();

                const finalizeLoaded = () => {
                    if (capturedGen > 0 && currentMediaGen !== capturedGen) return;
                    if (!img.naturalWidth || !img.naturalHeight) return;

                    const activeDuration = (state.mediaDuration && state.mediaDuration > 0) ? state.mediaDuration : duration;
                    const entry = {
                        img,
                        time: actualTime,
                        width: img.naturalWidth || frame.width,
                        height: img.naturalHeight || frame.height,
                        dar: frame.displayAspect || (frame.width / frame.height),
                        bytes: expectedBytes
                    };

                    let resolvedReqSlot = -1;
                    if (activeDuration > 0) {
                        const actualSlot = getSlotForTime(actualTime, activeDuration);
                        const slotCenter = getTimeForSlot(actualSlot, activeDuration);
                        const existing = storyboardCache.get(actualSlot);
                        if (!existing || Math.abs(actualTime - slotCenter) <= Math.abs(existing.time - slotCenter)) {
                            storeInMap(storyboardCache, actualSlot, entry, MAX_STORYBOARD_SLOTS);
                        }
                        if (Number.isFinite(reqTime)) {
                            resolvedReqSlot = getSlotForTime(reqTime, activeDuration);
                            if (resolvedReqSlot !== actualSlot) {
                                attemptedSlots.add(resolvedReqSlot);
                            }
                        }
                        if (inFlightSlot === actualSlot || inFlightSlot === resolvedReqSlot) {
                            inFlightSlot = -1;
                        }
                        if (inFlightPrefetchSlot === actualSlot || inFlightPrefetchSlot === resolvedReqSlot) {
                            inFlightPrefetchSlot = -1;
                        }
                    }

                    if (frame.isExact || !frame.isBackground) {
                        const exactKey = Math.round(actualTime * 10);
                        storeInMap(exactCache, exactKey, entry, MAX_EXACT_ENTRIES);
                    }

                    const isVisible = isHoverActive && el.timelineTooltip && el.timelineTooltip.classList.contains('visible') && state.currentHoverSec >= 0;
                    if (!isVisible || state.isAudioMode) return;

                    const hoverSec = state.currentHoverSec;
                    const incomingDelta = Math.abs(hoverSec - actualTime);
                    const currentDelta = currentDisplayedTime >= 0 ? Math.abs(hoverSec - currentDisplayedTime) : Infinity;

                    if ((frame.isExact && frame.reqId === latestReqId) ||
                        lastDrawnImg === null ||
                        incomingDelta + 0.02 < currentDelta ||
                        (frame.reqId > 0 && frame.reqId === latestReqId && incomingDelta <= Math.max(getSlotStep(activeDuration) * 1.5, 1.0))) {
                        drawFrame(entry, false);
                    }

                    if (activeDuration > 0) {
                        const curSlot = getSlotForTime(hoverSec, activeDuration);
                        triggerNextPrefetch(curSlot, activeDuration);
                    }
                };

                img.onload = () => {
                    if (typeof img.decode === 'function') {
                        img.decode().then(finalizeLoaded, finalizeLoaded);
                    } else {
                        finalizeLoaded();
                    }
                };
                img.src = frame.url;
            });
        },

        setMediaGen(gen) {
            const numericGen = Number(gen) || 0;
            if (numericGen > 0 && numericGen !== currentMediaGen) {
                App.Thumbnails.reset(numericGen);
            }
        },

        reset(nextMediaGen) {
            const el = App.Elements;
            const state = App.State;

            if (typeof nextMediaGen === 'number' && nextMediaGen > 0) {
                currentMediaGen = nextMediaGen;
            }

            storyboardCache.clear();
            exactCache.clear();
            attemptedSlots.clear();
            totalCacheBytes = 0;

            latestReqId = 0;
            lastDispatchTimestamp = 0;
            currentDisplayedTime = -1;
            lastDrawnImg = null;
            pendingPaintEntry = null;
            if (paintRafId) {
                cancelAnimationFrame(paintRafId);
                paintRafId = null;
            }
            inFlightSlot = -1;
            inFlightTimestamp = 0;
            inFlightPrefetchSlot = -1;
            inFlightPrefetchTs = 0;
            lastClientX = -1;
            lastVelocityTime = 0;
            currentVelocity = 0;
            scrubDirection = 1;
            currentAspect = 0;

            clearTimeout(settleTimeout);
            settleTimeout = null;
            clearTimeout(prefetchTimeout);
            prefetchTimeout = null;
            clearTimeout(throttleTimer);
            throttleTimer = null;
            pendingTargetTime = -1;
            pendingTargetSlot = -1;

            setHoverActive(false);

            if (el.thumbContainer) {
                el.thumbContainer.classList.remove('has-frame');
                el.thumbContainer.classList.remove('loading-frame');
                el.thumbContainer.style.width = '';
                el.thumbContainer.style.height = '';
            }
            if (el.thumbCanvas) {
                const ctx = getCanvasContext();
                if (ctx) ctx.clearRect(0, 0, el.thumbCanvas.width, el.thumbCanvas.height);
            }
            state.lastDisplayedThumbTime = -1;
        },

        onMouseLeave() {
            clearTimeout(settleTimeout);
            settleTimeout = null;
            clearTimeout(prefetchTimeout);
            prefetchTimeout = null;
            clearTimeout(throttleTimer);
            throttleTimer = null;
            if (paintRafId) {
                cancelAnimationFrame(paintRafId);
                paintRafId = null;
            }
            pendingPaintEntry = null;
            pendingTargetTime = -1;
            pendingTargetSlot = -1;
            inFlightSlot = -1;
            inFlightPrefetchSlot = -1;
            lastClientX = -1;
            lastVelocityTime = 0;
            currentVelocity = 0;
            scrubDirection = 1;
            setHoverActive(false);
        },

        updateVelocity(clientX) {
            const now = performance.now();
            if (lastClientX >= 0 && lastVelocityTime > 0) {
                const dt = (now - lastVelocityTime) / 1000;
                if (dt > 0.004) {
                    const dx = clientX - lastClientX;
                    if (dx > 1.5) scrubDirection = 1;
                    else if (dx < -1.5) scrubDirection = -1;
                    const instVelocity = Math.abs(dx) / dt;
                    currentVelocity = currentVelocity * 0.6 + instVelocity * 0.4;
                }
            }
            lastClientX = clientX;
            lastVelocityTime = now;
        },

        updateTrackSupport(videoTracks) {
            const realVideo = Array.isArray(videoTracks) && videoTracks.some(t => !t.albumart && !t.image);
            if (!realVideo && App.Elements && App.Elements.thumbContainer) {
                App.Elements.thumbContainer.classList.remove('has-frame');
                App.Elements.thumbContainer.classList.remove('loading-frame');
            }
        },

        request(hoverTime) {
            const el = App.Elements;
            const state = App.State;

            if (state.isAudioMode || !state.mediaDuration || state.mediaDuration <= 0) {
                if (el.thumbContainer) {
                    el.thumbContainer.classList.remove('has-frame');
                    el.thumbContainer.classList.remove('loading-frame');
                }
                return;
            }

            setHoverActive(true);

            const duration = state.mediaDuration;
            const clampedTime = Math.max(0, Math.min(Math.max(0, duration - 0.15), hoverTime));
            const slotIndex = getSlotForTime(clampedTime, duration);
            const slotTime = getTimeForSlot(slotIndex, duration);

            const cached = findBestCachedFrame(clampedTime, duration);

            if (cached) {
                drawFrame(cached.entry, true);
                if (cached.match === 'exact') {
                    clearTimeout(settleTimeout);
                    settleTimeout = null;
                    schedulePrefetch(slotIndex, duration);
                    return;
                }
                if (cached.match === 'slot') {
                    scheduleSettleExact(duration);
                    schedulePrefetch(slotIndex, duration);
                    return;
                }
            } else if (el.thumbContainer && !el.thumbContainer.classList.contains('has-frame')) {
                el.thumbContainer.classList.add('loading-frame');
            }

            if (!attemptedSlots.has(slotIndex) || !cached) {
                scheduleDispatch(slotTime, slotIndex);
            }
            scheduleSettleExact(duration);
        }
    };
})();
