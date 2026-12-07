(function () {
    'use strict';

    window.App = window.App || {};

    const storyboardCache = new Map();
    const exactCache = new Map();
    const pendingRequests = new Map();
    const lastRenderedReqId = new Map();
    const MAX_CACHE_ENTRIES = 250;
    const MAX_PENDING_REQUESTS = 64;
    // Requests that never produce a frame (superseded by a newer hover) must
    // not keep a slot marked as pending forever.
    const PENDING_REQUEST_TIMEOUT_MS = 5000;

    // Requests stay throttled, but rendering no longer is: 40 ms only paces the
    // decode/load of images that are not already in memory. Cached frames are
    // drawn immediately.
    const DISPATCH_INTERVAL_MS = 60;
    const MIN_RENDER_GAP_MS = 40;
    const SETTLE_DEBOUNCE_MS = 90;
    // Fast previews are quantized so tiny mouse jitter reuses the same seek.
    const FAST_TIME_QUANTUM_SEC = 0.25;
    // An exact frame is only requested once the cursor has settled.
    const SETTLE_MAX_VELOCITY_PX_S = 1200;
    const SETTLE_GOOD_FRAME_SEC = 0.4;
    // A slot-cache frame may be reused directly only when it is near the cursor;
    // otherwise it is shown as a fallback while a fresh frame is requested.
    const SLOT_CACHE_FRESH_SEC = 1.5;

    // Prefetch works one slot at a time behind the hover request; the native
    // worker can preempt it, so it never delays the frame under the cursor.
    const PREFETCH_IDLE_DELAY_MS = 120;
    const PREFETCH_NEXT_GAP_MS = 60;
    const PREFETCH_INFLIGHT_TIMEOUT_MS = 1200;
    const PREFETCH_MAX_VELOCITY_PX_S = 800;
    const PREFETCH_OFFSETS = [1, 2, 3, -1, -2, 4, -3];

    // Background storyboard: after the file is loaded, fill the slot grid so
    // later hovers are served from cache instead of seeking.
    const STORYBOARD_START_DELAY_MS = 700;
    const STORYBOARD_NEXT_GAP_MS = 90;
    const STORYBOARD_INFLIGHT_TIMEOUT_MS = 2000;
    const STORYBOARD_HOVER_GRACE_MS = 400;
    const STORYBOARD_MAX_VELOCITY_PX_S = 300;

    let latestReqId = 0;
    // Requests older than this belong to a previous file and must never be
    // drawn/cached for the current one (they can arrive after reset()).
    let minValidReqId = 1;
    let currentDisplayedSlot = -1;
    let currentDisplayedTime = -1;
    let currentDisplayedExact = false;

    let settleTimeout = null;
    let prefetchTimeout = null;
    let prefetchInflightTimeout = null;
    let prefetchQueue = [];
    let prefetchInFlight = false;
    let prefetchInFlightReqId = 0;
    let prefetchInFlightSlot = -1;
    const PREFETCH_MAX_ATTEMPTS = 2;
    const prefetchAttempts = new Map();
    let storyboardTimeout = null;
    let storyboardInflightTimeout = null;
    let storyboardQueue = [];
    let storyboardInFlight = false;
    let storyboardInFlightReqId = 0;
    let storyboardInFlightSlot = -1;
    let storyboardDuration = 0;
    // A slot that never produces a frame (placeholder-only scene, odd file)
    // must not block the queue: give up after a few attempts.
    const STORYBOARD_MAX_ATTEMPTS = 3;
    const storyboardAttempts = new Map();
    let throttleTimer = null;
    let renderPacingTimeout = null;

    let lastDispatchTimestamp = 0;
    let lastHoverDispatchAt = 0;
    let pendingTargetTime = -1;
    let pendingTargetSlot = -1;

    let lastRenderTimestamp = 0;
    let pendingRenderFrame = null;

    let lastClientX = -1;
    let lastVelocityTime = 0;
    let currentVelocity = 0;
    let scrubDirection = 1;
    let currentAspect = 0;

    function getSlotStep(duration) {
        if (!duration || duration <= 0) return 2.0;
        return Math.max(2.0, duration / 70);
    }

    function getTotalSlots(duration) {
        if (!duration || duration <= 0) return 70;
        const step = getSlotStep(duration);
        return Math.max(10, Math.ceil(duration / step));
    }

    function getSlotForTime(time, duration) {
        if (!duration || duration <= 0) return 0;
        const step = getSlotStep(duration);
        const total = getTotalSlots(duration);
        return Math.min(total - 1, Math.max(0, Math.floor(time / step)));
    }

    function getTimeForSlot(slot, duration) {
        const step = getSlotStep(duration);
        return Math.min(duration, (slot + 0.5) * step);
    }

    function getEffectiveVelocity() {
        if (performance.now() - lastVelocityTime > 120) return 0;
        return Math.abs(currentVelocity);
    }

    function findNearestCachedSlot(targetSlot, maxDeltaSlots) {
        if (storyboardCache.has(targetSlot)) return targetSlot;
        for (let d = 1; d <= maxDeltaSlots; d++) {
            const primary = targetSlot - (d * scrubDirection);
            if (primary >= 0 && storyboardCache.has(primary)) return primary;
            const secondary = targetSlot + (d * scrubDirection);
            if (secondary >= 0 && storyboardCache.has(secondary)) return secondary;
        }
        return -1;
    }

    function trimCache(map) {
        if (map.size > MAX_CACHE_ENTRIES) {
            const firstKey = map.keys().next().value;
            map.delete(firstKey);
        }
    }

    function prunePendingRequests(now = performance.now()) {
        for (const [reqId, req] of pendingRequests) {
            if (now - req.at > PENDING_REQUEST_TIMEOUT_MS) {
                pendingRequests.delete(reqId);
            }
        }
    }

    function isSlotPending(slot) {
        prunePendingRequests();
        for (const req of pendingRequests.values()) {
            if (req.slot === slot) return true;
        }
        return false;
    }

    function drawImageDirect(incomingImg, frameTime, isExact, slotIndex) {
        const el = App.Elements;
        const state = App.State;
        if (!el.thumbCanvas) return;
        const canvas = el.thumbCanvas;
        const ctx = canvas.getContext('2d');
        if (!ctx) return;

        state.lastDisplayedThumbTime = frameTime;
        currentDisplayedSlot = slotIndex !== undefined ? slotIndex : -1;
        currentDisplayedTime = frameTime;
        currentDisplayedExact = !!isExact;

        const iw = incomingImg.naturalWidth || 320;
        const ih = incomingImg.naturalHeight || 180;

        if (canvas.width !== iw || canvas.height !== ih) {
            canvas.width = iw;
            canvas.height = ih;
        }

        ctx.imageSmoothingEnabled = true;
        ctx.imageSmoothingQuality = 'high';
        ctx.drawImage(incomingImg, 0, 0, iw, ih);

        if (el.thumbContainer) el.thumbContainer.classList.add('has-frame');
    }

    function updateAspectRatio(incomingImg) {
        const el = App.Elements;
        if (!el.thumbContainer || !incomingImg.naturalWidth || !incomingImg.naturalHeight) return;

        const iw = incomingImg.naturalWidth;
        const ih = incomingImg.naturalHeight;
        const aspect = iw / ih;

        if (Math.abs(aspect - currentAspect) > 0.02) {
            currentAspect = aspect;
            let targetW, targetH;

            if (aspect >= 1.6) {
                targetW = 200;
                targetH = Math.max(76, Math.min(125, Math.round(targetW / aspect)));
            } else if (aspect >= 1.0) {
                targetH = 120;
                targetW = Math.max(120, Math.min(200, Math.round(targetH * aspect)));
            } else {
                targetH = 135;
                targetW = Math.max(80, Math.min(160, Math.round(targetH * aspect)));
            }

            el.thumbContainer.style.width = `${targetW}px`;
            el.thumbContainer.style.height = `${targetH}px`;
        }
    }

    function renderFrameToCanvas(frameSource, frameTime, isExact, slotIndex) {
        const el = App.Elements;
        if (!el.thumbContainer || !el.thumbCanvas || !frameSource) return;

        if (slotIndex !== undefined && slotIndex === currentDisplayedSlot && Math.abs(currentDisplayedTime - frameTime) < 0.05 && !isExact) {
            return;
        }

        const now = performance.now();
        const elapsed = now - lastRenderTimestamp;
        const cachedImage = frameSource instanceof HTMLImageElement && frameSource.complete && frameSource.naturalWidth > 0;

        // Only pace frames that still need to be decoded/loaded; a frame that is
        // already in memory should never wait for an artificial FPS cap.
        if (!isExact && !cachedImage && elapsed < MIN_RENDER_GAP_MS) {
            pendingRenderFrame = { frameSource, frameTime, isExact, slotIndex };
            if (!renderPacingTimeout) {
                renderPacingTimeout = setTimeout(() => {
                    renderPacingTimeout = null;
                    if (pendingRenderFrame) {
                        const target = pendingRenderFrame;
                        pendingRenderFrame = null;
                        renderFrameToCanvas(target.frameSource, target.frameTime, target.isExact, target.slotIndex);
                    }
                }, MIN_RENDER_GAP_MS - elapsed);
            }
            return;
        }

        if (renderPacingTimeout) {
            clearTimeout(renderPacingTimeout);
            renderPacingTimeout = null;
        }
        pendingRenderFrame = null;
        lastRenderTimestamp = now;

        if (cachedImage) {
            updateAspectRatio(frameSource);
            drawImageDirect(frameSource, frameTime, isExact, slotIndex);
            return;
        }

        const incomingImg = new Image();
        incomingImg.onload = () => {
            updateAspectRatio(incomingImg);
            drawImageDirect(incomingImg, frameTime, isExact, slotIndex);
        };
        incomingImg.src = typeof frameSource === 'string' ? frameSource : (frameSource.src || '');
    }

    function dispatchThumbnailRequest(time, exact, slotIndex, priority = 0) {
        prunePendingRequests();
        latestReqId++;
        const reqId = latestReqId;
        pendingRequests.set(reqId, {
            time,
            slot: slotIndex,
            exact,
            priority,
            at: performance.now()
        });
        while (pendingRequests.size > MAX_PENDING_REQUESTS) {
            pendingRequests.delete(pendingRequests.keys().next().value);
        }
        if (priority === 0) lastHoverDispatchAt = performance.now();
        window.mpvAPI.requestThumbnail(time, exact, reqId, priority);
        return reqId;
    }

    function scheduleDispatch(time, slotIndex) {
        pendingTargetTime = time;
        pendingTargetSlot = slotIndex;
        const now = performance.now();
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
                lastDispatchTimestamp = performance.now();
                if (pendingTargetTime >= 0) {
                    dispatchThumbnailRequest(pendingTargetTime, false, pendingTargetSlot);
                }
            }, DISPATCH_INTERVAL_MS - elapsed);
        }
    }

    function scheduleSettle(slotIndex, duration) {
        clearTimeout(settleTimeout);
        settleTimeout = setTimeout(() => {
            settleTimeout = null;
            const state = App.State;
            if (state.currentHoverSec < 0 || !state.mediaDuration) return;

            const clampedHover = Math.max(0, Math.min(state.mediaDuration, state.currentHoverSec));
            const hoverSlot = getSlotForTime(clampedHover, state.mediaDuration);
            if (hoverSlot !== slotIndex) return;
            if (getEffectiveVelocity() > SETTLE_MAX_VELOCITY_PX_S) return;

            if (currentDisplayedSlot === slotIndex && currentDisplayedExact &&
                Math.abs(currentDisplayedTime - clampedHover) < SETTLE_GOOD_FRAME_SEC) {
                return;
            }
            dispatchThumbnailRequest(clampedHover, true, hoverSlot);
        }, SETTLE_DEBOUNCE_MS);
    }

    function schedulePrefetchPump(delay = PREFETCH_NEXT_GAP_MS) {
        if (prefetchTimeout) return;
        prefetchTimeout = setTimeout(pumpPrefetch, delay);
    }

    function pumpPrefetch() {
        prefetchTimeout = null;
        const state = App.State;
        if (state.currentHoverSec < 0 || !state.mediaDuration) {
            prefetchQueue = [];
            return;
        }
        if (prefetchInFlight) return;

        // Prefetch yields to every hover request and to fast movement.
        if (getEffectiveVelocity() > PREFETCH_MAX_VELOCITY_PX_S) {
            schedulePrefetchPump(PREFETCH_NEXT_GAP_MS);
            return;
        }
        if (performance.now() - lastHoverDispatchAt < PREFETCH_IDLE_DELAY_MS) {
            schedulePrefetchPump(PREFETCH_NEXT_GAP_MS);
            return;
        }

        while (prefetchQueue.length > 0) {
            const slot = prefetchQueue.shift();
            if (storyboardCache.has(slot) || isSlotPending(slot)) continue;
            const attempts = (prefetchAttempts.get(slot) || 0) + 1;
            if (attempts > PREFETCH_MAX_ATTEMPTS) {
                prefetchAttempts.delete(slot);
                continue;
            }
            prefetchAttempts.set(slot, attempts);
            prefetchInFlight = true;
            prefetchInFlightSlot = slot;
            prefetchInFlightReqId = dispatchThumbnailRequest(getTimeForSlot(slot, state.mediaDuration), false, slot, 1);
            clearTimeout(prefetchInflightTimeout);
            prefetchInflightTimeout = setTimeout(() => {
                prefetchInflightTimeout = null;
                prefetchInFlight = false;
                // The native side superseded this request (a hover won) or it
                // never answered; forget it so the slot can be retried.
                pendingRequests.delete(prefetchInFlightReqId);
                prefetchInFlightReqId = 0;
                // The request may have been preempted by a hover before it
                // produced a frame; retry the slot later.
                if (prefetchInFlightSlot >= 0 && !storyboardCache.has(prefetchInFlightSlot)) {
                    prefetchQueue.unshift(prefetchInFlightSlot);
                }
                prefetchInFlightSlot = -1;
                schedulePrefetchPump(PREFETCH_NEXT_GAP_MS);
            }, PREFETCH_INFLIGHT_TIMEOUT_MS);
            return;
        }
    }

    function cancelPrefetch() {
        clearTimeout(prefetchTimeout);
        prefetchTimeout = null;
        clearTimeout(prefetchInflightTimeout);
        prefetchInflightTimeout = null;
        prefetchQueue = [];
        prefetchInFlight = false;
        prefetchInFlightReqId = 0;
        prefetchInFlightSlot = -1;
        prefetchAttempts.clear();
    }

    function schedulePrefetch(slotIndex, duration) {
        const total = getTotalSlots(duration);
        const dir = scrubDirection;
        const queue = [];
        for (const offset of PREFETCH_OFFSETS) {
            const targetSlot = slotIndex + offset * dir;
            if (targetSlot < 0 || targetSlot >= total) continue;
            if (queue.indexOf(targetSlot) !== -1) continue;
            queue.push(targetSlot);
        }
        prefetchQueue = queue;
        // Restart the idle countdown on every hover move so prefetch only runs
        // once the cursor pauses.
        clearTimeout(prefetchTimeout);
        prefetchTimeout = null;
        schedulePrefetchPump(PREFETCH_IDLE_DELAY_MS);
    }

    function scheduleStoryboardPump(delay = STORYBOARD_NEXT_GAP_MS) {
        if (storyboardTimeout) return;
        storyboardTimeout = setTimeout(pumpStoryboard, delay);
    }

    function pumpStoryboard() {
        storyboardTimeout = null;
        const state = App.State;
        if (!state.mediaDuration || state.mediaDuration <= 0 || state.isAudioMode) {
            storyboardQueue = [];
            return;
        }
        if (storyboardInFlight) return;

        // Hover and active scrubbing always win over background generation.
        if (state.currentHoverSec >= 0 && (getEffectiveVelocity() > STORYBOARD_MAX_VELOCITY_PX_S ||
            performance.now() - lastHoverDispatchAt < STORYBOARD_HOVER_GRACE_MS)) {
            scheduleStoryboardPump(STORYBOARD_NEXT_GAP_MS);
            return;
        }
        if (getEffectiveVelocity() > STORYBOARD_MAX_VELOCITY_PX_S) {
            scheduleStoryboardPump(STORYBOARD_NEXT_GAP_MS);
            return;
        }

        while (storyboardQueue.length > 0) {
            const slot = storyboardQueue.shift();
            if (storyboardCache.has(slot) || isSlotPending(slot)) continue;
            const attempts = (storyboardAttempts.get(slot) || 0) + 1;
            if (attempts > STORYBOARD_MAX_ATTEMPTS) {
                storyboardAttempts.delete(slot);
                continue;
            }
            storyboardAttempts.set(slot, attempts);
            storyboardInFlight = true;
            storyboardInFlightSlot = slot;
            storyboardInFlightReqId = dispatchThumbnailRequest(getTimeForSlot(slot, state.mediaDuration), false, slot, 2);
            clearTimeout(storyboardInflightTimeout);
            storyboardInflightTimeout = setTimeout(() => {
                storyboardInflightTimeout = null;
                storyboardInFlight = false;
                // The native side superseded this request (a hover won) or it
                // never answered; forget it so the slot can be retried.
                pendingRequests.delete(storyboardInFlightReqId);
                storyboardInFlightReqId = 0;
                if (storyboardInFlightSlot >= 0 && !storyboardCache.has(storyboardInFlightSlot)) {
                    storyboardQueue.unshift(storyboardInFlightSlot);
                }
                storyboardInFlightSlot = -1;
                scheduleStoryboardPump(STORYBOARD_NEXT_GAP_MS);
            }, STORYBOARD_INFLIGHT_TIMEOUT_MS);
            return;
        }
    }

    function cancelStoryboard() {
        clearTimeout(storyboardTimeout);
        storyboardTimeout = null;
        clearTimeout(storyboardInflightTimeout);
        storyboardInflightTimeout = null;
        storyboardQueue = [];
        storyboardInFlight = false;
        storyboardInFlightReqId = 0;
        storyboardInFlightSlot = -1;
        storyboardDuration = 0;
        storyboardAttempts.clear();
    }

    function startStoryboard(duration) {
        // The duration property can be re-sent for the same file (initial
        // estimate, track switch, seek) with a value differing by a few
        // milliseconds; do not restart a storyboard that is still filling
        // this file.
        if (storyboardDuration > 0 && Math.abs(storyboardDuration - duration) < 1.0 &&
            (storyboardInFlight || storyboardQueue.length > 0 || storyboardTimeout)) {
            return;
        }
        cancelStoryboard();
        storyboardDuration = duration;
        const state = App.State;
        if (state.isAudioMode || !duration || duration <= 0) return;

        const total = getTotalSlots(duration);
        // Start near the playback position (most hover starts there) and walk
        // outwards, so the interesting part of the timeline is ready first.
        const anchor = getSlotForTime(state.currentTime >= 0 ? state.currentTime : 0, duration);
        const slots = [];
        for (let i = 0; i < total; i++) slots.push(i);
        slots.sort((a, b) => Math.abs(a - anchor) - Math.abs(b - anchor));
        storyboardQueue = slots;
        scheduleStoryboardPump(STORYBOARD_START_DELAY_MS);
    }

    App.Thumbnails = {
        init() {
            const el = App.Elements;
            const state = App.State;

            window.mpvAPI.onThumbnailReady((data) => {
                if (!data || !data.data) return;

                const actualTime = typeof data.time === 'number' ? data.time : parseFloat(data.time);
                const reqTime = typeof data.requestedTime === 'number' ? data.requestedTime : parseFloat(data.requestedTime);
                const duration = state.mediaDuration || 0;
                const respReqId = data.reqId || 0;

                if (duration <= 0 || !isFinite(actualTime) || !isFinite(reqTime)) return;
                if (respReqId < minValidReqId) return;

                const pending = pendingRequests.get(respReqId);
                if (pending) pendingRequests.delete(respReqId);
                const wasExactRequest = !!(pending && pending.exact);

                if (respReqId === prefetchInFlightReqId) {
                    prefetchInFlight = false;
                    prefetchInFlightReqId = 0;
                    if (prefetchInFlightSlot >= 0) prefetchAttempts.delete(prefetchInFlightSlot);
                    prefetchInFlightSlot = -1;
                    clearTimeout(prefetchInflightTimeout);
                    prefetchInflightTimeout = null;
                    schedulePrefetchPump(PREFETCH_NEXT_GAP_MS);
                } else if (respReqId === storyboardInFlightReqId) {
                    storyboardInFlight = false;
                    storyboardInFlightReqId = 0;
                    if (storyboardInFlightSlot >= 0) storyboardAttempts.delete(storyboardInFlightSlot);
                    storyboardInFlightSlot = -1;
                    clearTimeout(storyboardInflightTimeout);
                    storyboardInflightTimeout = null;
                    scheduleStoryboardPump(STORYBOARD_NEXT_GAP_MS);
                }

                const respSlot = getSlotForTime(reqTime, duration);
                const img = new Image();
                img.onload = () => {
                    storyboardCache.set(respSlot, { img, time: actualTime });
                    exactCache.set(Math.round(actualTime * 100), { img, time: actualTime });
                    trimCache(storyboardCache);
                    trimCache(exactCache);

                    const isVisible = el.timelineTooltip && el.timelineTooltip.style.display !== 'none' && state.currentHoverSec >= 0;
                    if (!isVisible) return;

                    const previousReqId = lastRenderedReqId.get(respSlot) || 0;
                    if (respReqId < previousReqId) return;

                    const curHoverSlot = getSlotForTime(state.currentHoverSec, duration);
                    const step = getSlotStep(duration);
                    // Accept every frame that belongs to the hovered area; a
                    // newer request id no longer invalidates a valid answer.
                    // Neighbouring prefetch/storyboard frames must not repaint
                    // the tooltip with a picture far away from the cursor.
                    const closeTolerance = Math.min(step * 1.5, 3.0);
                    const isSameSlot = respSlot === curHoverSlot;
                    const isClose = Math.abs(state.currentHoverSec - actualTime) <= closeTolerance;
                    const isExactMatch = wasExactRequest && Math.abs(state.currentHoverSec - actualTime) < 0.5;

                    if (isSameSlot || isClose || isExactMatch) {
                        lastRenderedReqId.set(respSlot, respReqId);
                        renderFrameToCanvas(img, actualTime, isExactMatch, respSlot);
                    }
                };
                img.src = data.data;
            });
        },

        reset() {
            const el = App.Elements;
            const state = App.State;

            storyboardCache.clear();
            exactCache.clear();
            pendingRequests.clear();
            lastRenderedReqId.clear();
            // Keep req ids monotonic across files so late answers from the
            // previous file can be told apart from the current one.
            minValidReqId = latestReqId + 1;
            storyboardDuration = 0;
            lastDispatchTimestamp = 0;
            lastHoverDispatchAt = 0;
            lastRenderTimestamp = 0;
            currentDisplayedSlot = -1;
            currentDisplayedTime = -1;
            currentDisplayedExact = false;
            lastClientX = -1;
            lastVelocityTime = 0;
            currentVelocity = 0;
            scrubDirection = 1;
            currentAspect = 0;

            clearTimeout(settleTimeout);
            settleTimeout = null;
            cancelPrefetch();
            cancelStoryboard();
            clearTimeout(throttleTimer);
            throttleTimer = null;
            clearTimeout(renderPacingTimeout);
            renderPacingTimeout = null;
            pendingRenderFrame = null;
            pendingTargetTime = -1;
            pendingTargetSlot = -1;

            if (el.thumbContainer) el.thumbContainer.classList.remove('has-frame');
            if (el.thumbCanvas) {
                const ctx = el.thumbCanvas.getContext('2d');
                if (ctx) ctx.clearRect(0, 0, el.thumbCanvas.width, el.thumbCanvas.height);
            }
            state.isNativeVideoThumbSupported = false;
            state.lastThumbVideoSrc = '';
            state.lastDisplayedThumbTime = -1;
        },

        onMouseLeave() {
            clearTimeout(settleTimeout);
            settleTimeout = null;
            cancelPrefetch();
            clearTimeout(throttleTimer);
            throttleTimer = null;
            clearTimeout(renderPacingTimeout);
            renderPacingTimeout = null;
            pendingRenderFrame = null;
            pendingTargetTime = -1;
            pendingTargetSlot = -1;
            currentDisplayedSlot = -1;
            currentDisplayedTime = -1;
            currentDisplayedExact = false;
            lastClientX = -1;
            lastVelocityTime = 0;
            currentVelocity = 0;
            scrubDirection = 1;
            currentAspect = 0;
        },

        updateVelocity(clientX) {
            const now = performance.now();
            if (lastClientX >= 0 && lastVelocityTime > 0) {
                const dt = (now - lastVelocityTime) / 1000;
                if (dt > 0.005) {
                    const dx = clientX - lastClientX;
                    if (dx > 2) scrubDirection = 1;
                    else if (dx < -2) scrubDirection = -1;
                    const instVelocity = Math.abs(dx) / dt;
                    currentVelocity = currentVelocity * 0.7 + instVelocity * 0.3;
                }
            }
            lastClientX = clientX;
            lastVelocityTime = now;
        },

        updateTrackSupport(videoTracks) {
            App.State.isNativeVideoThumbSupported = false;
        },

        // Called whenever the media duration becomes known/changes: start (or
        // cancel) background storyboard generation for the new file.
        onDuration(duration) {
            const state = App.State;
            if (state.isAudioMode || !duration || duration <= 0) {
                cancelStoryboard();
                return;
            }
            startStoryboard(duration);
        },

        // Prime the thumbnail instance after a file is loaded so the first real
        // hover does not pay for the initial load/screenshot.
        warm() {
            const state = App.State;
            if (state.isAudioMode || !state.mediaDuration || state.mediaDuration <= 0) return;
            dispatchThumbnailRequest(0, false, 0);
        },

        request(hoverTime) {
            const el = App.Elements;
            const state = App.State;

            if (state.isAudioMode || !state.mediaDuration || state.mediaDuration <= 0) {
                if (el.thumbContainer) el.thumbContainer.classList.remove('has-frame');
                return;
            }

            const duration = state.mediaDuration;
            const hoverSec = Math.max(0, Math.min(duration, hoverTime));
            const slotIndex = getSlotForTime(hoverSec, duration);
            const fastTime = Math.max(0, Math.min(duration,
                Math.round(hoverSec / FAST_TIME_QUANTUM_SEC) * FAST_TIME_QUANTUM_SEC));

            const exactKey = Math.round(hoverSec * 100);
            const cachedExact = exactCache.get(exactKey);
            if (cachedExact) {
                renderFrameToCanvas(cachedExact.img, cachedExact.time, true, slotIndex);
                schedulePrefetch(slotIndex, duration);
                return;
            }

            const cachedSlot = storyboardCache.get(slotIndex);
            if (cachedSlot && Math.abs(cachedSlot.time - hoverSec) <= SLOT_CACHE_FRESH_SEC) {
                renderFrameToCanvas(cachedSlot.img, cachedSlot.time, false, slotIndex);
                scheduleSettle(slotIndex, duration);
                schedulePrefetch(slotIndex, duration);
                return;
            }

            // Show the closest known frame immediately, but never let it block
            // the fresh request for the exact hovered position.
            if (cachedSlot) {
                renderFrameToCanvas(cachedSlot.img, cachedSlot.time, false, slotIndex);
            } else {
                const nearestSlot = findNearestCachedSlot(slotIndex, 4);
                if (nearestSlot >= 0) {
                    const nearest = storyboardCache.get(nearestSlot);
                    if (nearest && nearest.img) {
                        renderFrameToCanvas(nearest.img, nearest.time, false, nearestSlot);
                    }
                }
            }

            scheduleDispatch(fastTime, slotIndex);
            scheduleSettle(slotIndex, duration);
            schedulePrefetch(slotIndex, duration);
        }
    };
})();
