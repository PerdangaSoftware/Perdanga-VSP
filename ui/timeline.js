(function () {
    'use strict';

    window.App = window.App || {};

    let scrubThrottle = false;
    let hoverRafPending = false;
    let latestHoverClientX = -1;
    let isPointerOverTimeline = false;
    let tooltipSmoothLeft = -1;
    let tooltipTargetLeft = -1;
    let tooltipRafId = null;
    let tooltipLastAnimTs = 0;
    let lastRawClientX = -1;
    let cachedTooltipWidth = 218;
    let lastTimeText = '';
    let lastFrameText = '';
    let lastChapterText = '';

    function computeClampedLeft(clientX) {
        const safePad = 12;
        const w = cachedTooltipWidth > 0 ? cachedTooltipWidth : 218;
        const rawLeft = clientX - (w * 0.5);
        return Math.max(safePad, Math.min(window.innerWidth - w - safePad, rawLeft));
    }

    function applyTooltipTransform(leftPx) {
        const el = App.Elements;
        if (el && el.timelineTooltip) {
            el.timelineTooltip.style.transform = `translate3d(${leftPx.toFixed(2)}px, 0, 0)`;
        }
    }

    function updateTooltipPosition(now) {
        if (tooltipTargetLeft < 0) {
            tooltipRafId = null;
            return;
        }
        if (tooltipSmoothLeft < 0) {
            tooltipSmoothLeft = tooltipTargetLeft;
        } else {
            const dt = tooltipLastAnimTs > 0 ? Math.min(0.05, Math.max(0.001, (now - tooltipLastAnimTs) / 1000)) : 0.016;
            const alpha = 1 - Math.exp(-24 * dt);
            tooltipSmoothLeft += (tooltipTargetLeft - tooltipSmoothLeft) * alpha;
        }
        tooltipLastAnimTs = now;
        applyTooltipTransform(tooltipSmoothLeft);

        if (Math.abs(tooltipTargetLeft - tooltipSmoothLeft) > 0.08) {
            tooltipRafId = requestAnimationFrame(updateTooltipPosition);
        } else {
            tooltipSmoothLeft = tooltipTargetLeft;
            applyTooltipTransform(tooltipSmoothLeft);
            tooltipRafId = null;
            tooltipLastAnimTs = 0;
        }
    }

    App.Timeline = {
        init() {
            const el = App.Elements;
            const state = App.State;

            App.Timeline.updateRect();
            window.addEventListener('resize', App.Timeline.updateRect, { passive: true });
            el.progressWrapper.addEventListener('mouseenter', App.Timeline.updateRect, { passive: true });

            el.progressWrapper.addEventListener('mousedown', (e) => {
                if (!state.isVideoLoaded || e.button !== 0) return;
                App.Timeline.updateRect();
                state.isMouseDownOnTimeline = true;
                state.isDraggingTimeline = false;
                state.mouseDownClientX = e.clientX;
                state.mouseDownClientY = e.clientY;
            });

            window.addEventListener('mousemove', (e) => {
                App.OSD.resetUIHider(e);
                if (!state.isMouseDownOnTimeline) return;

                if (!state.isDraggingTimeline) {
                    const deltaX = Math.abs(e.clientX - state.mouseDownClientX);
                    const deltaY = Math.abs(e.clientY - state.mouseDownClientY);
                    if (deltaX > 4 || deltaY > 4) {
                        state.isDraggingTimeline = true;
                        el.progressWrapper.classList.add('scrubbing');
                        window.mpvAPI.setProperty('pause', true);
                    }
                }

                if (state.isDraggingTimeline) {
                    const time = App.Timeline.getTimeFromMouseEvent(e);
                    el.progressBar.value = time;
                    state.lastProgressBarValue = time;
                    App.Timeline.updateProgressBarFill(time);
                    const newTimeStr = App.Utils.formatTime(time);
                    if (newTimeStr !== state.lastTimeStr) {
                        el.currentTimeEl.textContent = newTimeStr;
                        state.lastTimeStr = newTimeStr;
                    }
                    App.Timeline.handleHoverAt(e.clientX);
                }
            }, { passive: true });

            window.addEventListener('mouseup', (e) => {
                if (!state.isMouseDownOnTimeline) return;

                const time = App.Timeline.getTimeFromMouseEvent(e);
                const wasDragging = state.isDraggingTimeline;

                if (wasDragging) {
                    state.isDraggingTimeline = false;
                    el.progressWrapper.classList.remove('scrubbing');
                    App.Timeline.performSeek(time, true);
                    if (state.isVideoPlayingIntent) {
                        window.mpvAPI.setProperty('pause', false);
                    }
                } else {
                    App.Timeline.performSeek(time, true);
                }

                state.isMouseDownOnTimeline = false;

                if (!isPointerOverTimeline) {
                    App.Timeline.hideTooltip(true);
                }
            });

            el.progressWrapper.addEventListener('mouseenter', (e) => {
                if (!state.isVideoLoaded || !state.mediaDuration) return;
                isPointerOverTimeline = true;
                App.Timeline.updateRect();
                latestHoverClientX = e.clientX;
                App.Timeline.handleHoverAt(e.clientX);
            });

            el.progressWrapper.addEventListener('mousemove', (e) => {
                if (!state.isVideoLoaded || !state.mediaDuration) return;
                isPointerOverTimeline = true;
                latestHoverClientX = e.clientX;
                if (hoverRafPending) return;
                hoverRafPending = true;

                requestAnimationFrame(() => {
                    hoverRafPending = false;
                    if (isPointerOverTimeline || state.isDraggingTimeline) {
                        App.Timeline.handleHoverAt(latestHoverClientX);
                    }
                });
            }, { passive: true });

            el.progressWrapper.addEventListener('mouseleave', () => {
                isPointerOverTimeline = false;
                if (!state.isDraggingTimeline) {
                    App.Timeline.hideTooltip(false);
                }
            });
        },

        hideTooltip(force = false) {
            const el = App.Elements;
            const state = App.State;
            if (!force && state.isDraggingTimeline) return;
            if (el && el.timelineTooltip) {
                el.timelineTooltip.classList.remove('visible');
            }
            state.currentHoverSec = -1;
            tooltipTargetLeft = -1;
            tooltipSmoothLeft = -1;
            tooltipLastAnimTs = 0;
            lastRawClientX = -1;
            if (tooltipRafId) {
                cancelAnimationFrame(tooltipRafId);
                tooltipRafId = null;
            }
            if (App.Thumbnails && typeof App.Thumbnails.onMouseLeave === 'function') {
                App.Thumbnails.onMouseLeave();
            }
        },

        refreshTooltipClamping() {
            const el = App.Elements;
            if (!el || !el.timelineTooltip || !el.timelineTooltip.classList.contains('visible')) return;
            const measured = el.timelineTooltip.offsetWidth;
            if (measured > 0) {
                cachedTooltipWidth = measured;
            }
            if (lastRawClientX >= 0) {
                const clampedLeft = computeClampedLeft(lastRawClientX);
                tooltipTargetLeft = clampedLeft;
                if (tooltipSmoothLeft < 0 || !tooltipRafId) {
                    tooltipSmoothLeft = clampedLeft;
                    applyTooltipTransform(clampedLeft);
                }
            }
        },

        handleHoverAt(clientX) {
            const el = App.Elements;
            const state = App.State;
            App.Thumbnails.updateVelocity(clientX);
            const sec = App.Timeline.getTimeFromMouseEvent({ clientX });
            if (isNaN(sec)) return;
            state.currentHoverSec = sec;
            lastRawClientX = clientX;

            let hoverChapterTitle = '';
            if (state.chaptersEnabled && state.mediaChapters.length > 0) {
                let hoverIdx = -1;
                for (let i = state.mediaChapters.length - 1; i >= 0; i--) {
                    if (state.mediaChapters[i].time <= sec) {
                        hoverIdx = i;
                        break;
                    }
                }
                if (hoverIdx !== -1) {
                    hoverChapterTitle = App.Playlist.getChapterTitle(state.mediaChapters[hoverIdx], hoverIdx);
                }
            }

            const frameNumber = state.currentFps > 0 ? Math.round(sec * state.currentFps) : 0;
            const detailedTime = App.Utils.formatDetailedTime(sec);
            const frameStr = `Frame ${frameNumber}`;

            if (el.thumbTimeEl && lastTimeText !== detailedTime) {
                el.thumbTimeEl.textContent = detailedTime;
                lastTimeText = detailedTime;
            }
            if (el.thumbFrameEl && lastFrameText !== frameStr) {
                el.thumbFrameEl.textContent = frameStr;
                lastFrameText = frameStr;
            }
            let chapterChanged = false;
            if (el.thumbChapterEl && lastChapterText !== hoverChapterTitle) {
                lastChapterText = hoverChapterTitle;
                if (hoverChapterTitle) {
                    el.thumbChapterEl.textContent = hoverChapterTitle;
                    el.thumbChapterEl.style.display = 'block';
                } else {
                    el.thumbChapterEl.textContent = '';
                    el.thumbChapterEl.style.display = 'none';
                }
                chapterChanged = true;
            }

            const wasVisible = el.timelineTooltip.classList.contains('visible');
            if (!wasVisible) {
                el.timelineTooltip.classList.add('visible');
            }

            if (state.isAudioMode) {
                el.thumbContainer.classList.remove('has-frame');
                el.thumbContainer.classList.remove('loading-frame');
            } else {
                App.Thumbnails.request(sec);
            }

            if (!wasVisible || chapterChanged) {
                const measured = el.timelineTooltip.offsetWidth;
                if (measured > 0) {
                    cachedTooltipWidth = measured;
                }
            }

            const clampedLeft = computeClampedLeft(clientX);
            tooltipTargetLeft = clampedLeft;
            if (tooltipSmoothLeft < 0 || !wasVisible) {
                tooltipSmoothLeft = clampedLeft;
                applyTooltipTransform(clampedLeft);
            } else if (!tooltipRafId) {
                tooltipLastAnimTs = performance.now();
                tooltipRafId = requestAnimationFrame(updateTooltipPosition);
            }
        },

        updateRect() {
            const el = App.Elements;
            if (el.progressWrapper) {
                App.State.cachedProgressRect = el.progressWrapper.getBoundingClientRect();
            }
            App.Timeline.refreshTooltipClamping();
        },

        updateProgressBarFill(val) {
            const max = App.State.mediaDuration > 0 ? App.State.mediaDuration : 100;
            const pct = Math.max(0, Math.min(100, (val / max) * 100));
            App.Elements.progressBar.style.setProperty('--progress-pct', `${pct}%`);
        },

        getTimeFromMouseEvent(e) {
            const state = App.State;
            if (!state.mediaDuration) return 0;
            if (!state.cachedProgressRect) App.Timeline.updateRect();
            const rect = state.cachedProgressRect;
            if (!rect || rect.width <= 0) return 0;

            const thumbOffset = 6;
            const availableWidth = rect.width - (thumbOffset * 2);
            if (availableWidth <= 0) return 0;

            const clickX = e.clientX - rect.left - thumbOffset;
            const pos = Math.max(0, Math.min(1, clickX / availableWidth));
            const rawTime = pos * state.mediaDuration;
            const fps = state.currentFps > 0 ? state.currentFps : 24;
            const frameTime = Math.round(rawTime * fps) / fps;
            return Math.max(0, Math.min(state.mediaDuration, frameTime));
        },

        performSeek(time, isFinal = false) {
            const state = App.State;
            const el = App.Elements;

            el.progressBar.value = time;
            state.lastProgressBarValue = time;
            App.Timeline.updateProgressBarFill(time);
            const newTimeStr = App.Utils.formatTime(time);
            el.currentTimeEl.textContent = newTimeStr;
            state.lastTimeStr = newTimeStr;

            if (isFinal) {
                state.seekLockoutUntil = Date.now() + 200;
                window.mpvAPI.seek(time, true, true);
            } else if (!scrubThrottle) {
                window.mpvAPI.seek(time, true, false);
                scrubThrottle = true;
                setTimeout(() => { scrubThrottle = false; }, 30);
            }
        },

        accumulateSeek(delta) {
            const state = App.State;
            const el = App.Elements;
            if (!state.isVideoLoaded) return;
            const duration = state.mediaDuration || 0;

            if (state.arrowSeekTimelineEnabled !== false) {
                App.OSD.showUI();
                App.OSD.resetUIHider();
            } else {
                state.arrowSeekGraceUntil = Date.now() + 700;
                App.OSD.hideUI();
            }

            if (state.isAccumulatingSeek && state.seekAccumulator !== 0 && Math.sign(delta) !== Math.sign(state.seekAccumulator)) {
                state.baseSeekTime = Math.max(0, Math.min(duration, state.baseSeekTime + state.seekAccumulator));
                state.seekAccumulator = 0;
            }

            if (!state.isAccumulatingSeek) {
                state.baseSeekTime = state.currentTime;
                state.isAccumulatingSeek = true;
                state.smoothSeekCurrent = state.baseSeekTime;

                const animateSmoothSeek = () => {
                    if (!state.isAccumulatingSeek) return;
                    state.smoothSeekCurrent += (state.smoothSeekTarget - state.smoothSeekCurrent) * 0.35;
                    el.progressBar.value = state.smoothSeekCurrent;
                    App.Timeline.updateProgressBarFill(state.smoothSeekCurrent);
                    state.smoothSeekRaf = requestAnimationFrame(animateSmoothSeek);
                };
                state.smoothSeekRaf = requestAnimationFrame(animateSmoothSeek);
                window.mpvAPI.setProperty('pause', true);
            }

            const rawTarget = state.baseSeekTime + state.seekAccumulator + delta;
            const targetTime = Math.max(0, Math.min(duration, rawTarget));
            state.seekAccumulator = targetTime - state.baseSeekTime;
            state.smoothSeekTarget = targetTime;

            const now = Date.now();
            if (now - state.lastVisualSeekUpdate > 60) {
                state.lastVisualSeekUpdate = now;
                const newTimeStr = App.Utils.formatTime(targetTime);
                if (newTimeStr !== state.lastTimeStr) {
                    el.currentTimeEl.textContent = newTimeStr;
                    state.lastTimeStr = newTimeStr;
                }
                if (state.seekAccumulator !== 0) {
                    const direction = state.seekAccumulator > 0 ? 1 : -1;
                    App.OSD.showSeekOverlay(direction, state.seekAccumulator);
                } else {
                    App.OSD.hideSeekOverlay();
                }
                window.mpvAPI.seek(targetTime, true, false);
            }

            clearTimeout(state.seekAccumulatorTimer);
            state.seekAccumulatorTimer = setTimeout(() => {
                state.isAccumulatingSeek = false;
                cancelAnimationFrame(state.smoothSeekRaf);

                el.progressBar.value = targetTime;
                state.lastProgressBarValue = targetTime;
                App.Timeline.updateProgressBarFill(targetTime);
                const finalTimeStr = App.Utils.formatTime(targetTime);
                el.currentTimeEl.textContent = finalTimeStr;
                state.lastTimeStr = finalTimeStr;
                state.currentTime = targetTime;

                state.seekLockoutUntil = Date.now() + 300;
                window.mpvAPI.seek(targetTime, true, true);
                state.seekAccumulator = 0;
                App.OSD.hideSeekOverlay();

                if (state.isVideoPlayingIntent) {
                    window.mpvAPI.setProperty('pause', false);
                }

                if (state.arrowSeekTimelineEnabled !== false) {
                    App.OSD.resetUIHider();
                } else {
                    state.arrowSeekGraceUntil = Date.now() + 500;
                    App.OSD.hideUI();
                }
            }, 450);
        },

        renderMarkers() {
            const el = App.Elements;
            const state = App.State;
            el.markersContainer.innerHTML = '';
            if (!state.chaptersEnabled || !state.mediaDuration || state.mediaChapters.length === 0) return;

            state.mediaChapters.forEach((chap, idx) => {
                if (chap.time > state.mediaDuration) return;
                const marker = document.createElement('div');
                marker.className = 'chapter-marker';
                marker.style.left = `${(chap.time / state.mediaDuration) * 100}%`;
                marker.addEventListener('mousedown', (e) => e.stopPropagation());
                marker.addEventListener('click', (e) => {
                    e.stopPropagation();
                    state.seekLockoutUntil = Date.now() + 300;
                    window.mpvAPI.seek(parseFloat(chap.time), true, true);
                    App.OSD.show('CHAPTER', App.Playlist.getChapterTitle(chap, idx));
                });
                el.markersContainer.appendChild(marker);
            });
        }
    };
})();