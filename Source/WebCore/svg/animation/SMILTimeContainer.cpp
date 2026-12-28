/*
 * Copyright (C) 2008-2026 Apple Inc. All rights reserved.
 * Copyright (C) 2013 Google Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE. 
 */

#include "config.h"
#include "SMILTimeContainer.h"

#include "DocumentPage.h"
#include "ElementIterator.h"
#include "Page.h"
#include "SVGElementTypeHelpers.h"
#include "SVGSMILElement.h"
#include "SVGSVGElement.h"
#include "ScopedEventQueue.h"
#include "TypedElementDescendantIteratorInlines.h"
#include <ranges>

namespace WebCore {

static const Seconds SMILAnimationFrameDelay { 1_s / 60. };
static const Seconds SMILAnimationFrameThrottledDelay { 1_s / 30. };

DEFINE_ALLOCATOR_WITH_HEAP_IDENTIFIER(SMILTimeContainer);

SMILTimeContainer::SMILTimeContainer(SVGSVGElement& owner)
    : m_timer(*this, &SMILTimeContainer::timerFired)
    , m_ownerSVGElement(owner)
{
}

void SMILTimeContainer::schedule(SVGSMILElement* animation, SVGElement* target, const QualifiedName& attributeName)
{
    ASSERT(animation->timeContainer() == this);
    ASSERT(target);
    ASSERT(animation->hasValidAttributeName());

    ElementAttributePair key(target, attributeName);
    auto& animations = m_scheduledAnimations.add(key, AnimationsVector()).iterator->value;
    ASSERT(!animations.containsIf([&](auto& item) { return item.ptr() == animation; }));
    animations.append(*animation);

    SMILTime nextFireTime = animation->nextProgressTime();
    if (nextFireTime.isFinite())
        notifyIntervalsChanged();
}

void SMILTimeContainer::unschedule(SVGSMILElement* animation, SVGElement* target, const QualifiedName& attributeName)
{
    ASSERT(animation->timeContainer() == this);

    ElementAttributePair key(target, attributeName);
    auto it = m_scheduledAnimations.find(key);
    ASSERT(it != m_scheduledAnimations.end());
    if (it == m_scheduledAnimations.end())
        return;
    bool wasRemoved = it->value.removeFirstMatching([&](auto& item) { return item.ptr() == animation; });
    ASSERT_UNUSED(wasRemoved, wasRemoved);
}

void SMILTimeContainer::notifyIntervalsChanged()
{
    // Schedule updateAnimations() to be called asynchronously so multiple intervals
    // can change with updateAnimations() only called once at the end. This includes a paused
    // timeline: its time does not advance, but the change still applies to the current time.
    if (!m_beginTime || !Page::nonUtilityPageCount())
        return;
    m_timer.startOneShot(0_s);
}

Seconds SMILTimeContainer::animationFrameDelay() const
{
    auto* page = m_ownerSVGElement->document().page();
    if (!page)
        return SMILAnimationFrameDelay;
    return (page->isLowPowerModeEnabled() || page->isAggressiveThermalMitigationEnabled()) ? SMILAnimationFrameThrottledDelay : SMILAnimationFrameDelay;
}

SMILTime SMILTimeContainer::elapsed() const
{
    if (!m_beginTime)
        return 0_s;
    if (isPaused())
        return m_accumulatedActiveTime;
    return MonotonicTime::now() + m_accumulatedActiveTime - lastResumeTime();
}

bool SMILTimeContainer::isActive() const
{
    return !!m_beginTime && !isPaused();
}

bool SMILTimeContainer::isPaused() const
{
    return !!m_pauseTime;
}

bool SMILTimeContainer::hasAnimations() const
{
    for (auto& animations : m_scheduledAnimations.values()) {
        if (!animations.isEmpty())
            return true;
    }
    return false;
}

bool SMILTimeContainer::isStarted() const
{
    return !!m_beginTime;
}

void SMILTimeContainer::begin()
{
    if (isStarted())
        return;

    ASSERT(Page::nonUtilityPageCount());
    if (!Page::nonUtilityPageCount())
        return;

    MonotonicTime now = MonotonicTime::now();
    m_beginTime = m_resumeTime = now;
    if (m_pauseTime) {
        m_pauseTime = now;
        m_accumulatedActiveTime = 0_s;
    }
    updateAnimations(0_s);

    // If 'm_presetStartTime' is set, the timeline was modified via setElapsed() before the document began.
    // Seek only after the timeline began at 0, so animations that are active at 0 see the seek as well.
    if (auto presetStartTime = std::exchange(m_presetStartTime, 0_s))
        setElapsed(presetStartTime);
}

void SMILTimeContainer::pause()
{
    ASSERT(!isPaused());

    m_pauseTime = MonotonicTime::now();
    if (m_beginTime) {
        m_accumulatedActiveTime += m_pauseTime - lastResumeTime();
        m_timer.stop();
    }
}

void SMILTimeContainer::resume()
{
    ASSERT(isPaused());
    ASSERT(Page::nonUtilityPageCount());
    if (!Page::nonUtilityPageCount())
        return;

    m_resumeTime = MonotonicTime::now();
    m_pauseTime = MonotonicTime();
    startTimer(elapsed(), 0);
}

void SMILTimeContainer::setElapsed(SMILTime time)
{
    // SVG images reset their timelines when their documents go away (see CachedImage::allClientsRemoved()), and a
    // document can outlive every page in its process. Without a page, there's nothing to update.
    if (!Page::nonUtilityPageCount())
        return;

    // If the document didn't begin yet, record a new start time, we'll seek to once its possible.
    if (!m_beginTime) {
        m_presetStartTime = Seconds(time.value());
        return;
    }

    bool isRewind = time < elapsed();

    if (m_beginTime)
        m_timer.stop();

    MonotonicTime now = MonotonicTime::now();
    m_beginTime = now - Seconds { time.value() };

    m_resumeTime = MonotonicTime();
    if (m_pauseTime) {
        m_pauseTime = now;
        m_accumulatedActiveTime = Seconds(time.value());
    } else
        m_accumulatedActiveTime = 0_s;

    processScheduledAnimations([&](auto& animation) {
        if (isRewind)
            animation.clearInstanceTimesForRewind(time);
        animation.reset();
    });

    updateAnimations(time, true);
}

void SMILTimeContainer::startTimer(SMILTime elapsed, SMILTime fireTime, SMILTime minimumDelay)
{
    if (!m_beginTime || isPaused())
        return;

    if (!fireTime.isFinite())
        return;

    ASSERT(Page::nonUtilityPageCount());
    if (!Page::nonUtilityPageCount())
        return;

    SMILTime delay = std::max(fireTime - elapsed, minimumDelay);
    m_timer.startOneShot(1_s * delay.value());
}

void SMILTimeContainer::timerFired()
{
    ASSERT(!!m_beginTime);
    updateAnimations(elapsed());
}

void SMILTimeContainer::updateDocumentOrderIndexes()
{
    unsigned timingElementCount = 0;

    for (auto& smilElement : descendantsOfType<SVGSMILElement>(m_ownerSVGElement.get()))
        smilElement.setDocumentOrderIndex(timingElementCount++);

    m_documentOrderIndexesDirty = false;
}

struct PriorityCompare {
    PriorityCompare(SMILTime elapsed) : m_elapsed(elapsed) {}
    NODELETE bool operator()(auto& a, auto& b)
    {
        // FIXME: This should also consider possible timing relations between the elements.
        SMILTime aBegin = a->intervalBegin();
        SMILTime bBegin = b->intervalBegin();
        // Frozen elements need to be prioritized based on their previous interval.
        aBegin = a->isFrozen() && m_elapsed < aBegin ? a->previousIntervalBegin() : aBegin;
        bBegin = b->isFrozen() && m_elapsed < bBegin ? b->previousIntervalBegin() : bBegin;
        if (aBegin == bBegin)
            return a->documentOrderIndex() < b->documentOrderIndex();
        return aBegin < bBegin;
    }
    SMILTime m_elapsed;
};

void SMILTimeContainer::sortByPriority(AnimationsVector& animations, SMILTime elapsed)
{
    if (m_documentOrderIndexesDirty)
        updateDocumentOrderIndexes();
    std::ranges::sort(animations, PriorityCompare(elapsed));
}

void SMILTimeContainer::processScheduledAnimations(NOESCAPE const Function<void(SVGSMILElement&)>& callback)
{
    for (auto& animations : copyToVector(m_scheduledAnimations.values())) {
        for (auto& weakAnimation : animations)
            callback(protect(weakAnimation));
    }
}

void SMILTimeContainer::updateIntervals(const Vector<AnimationsVector>& scheduledAnimations, SMILTime elapsed)
{
    // Intervals can begin, end and restart several times between two frames. Visit those times in order,
    // so that each one is seen by the dependents of the interval and dispatches its events. Intervals can
    // be arbitrarily short, so the number of visited times needs a limit. Past it, an animation moves on
    // by one interval per frame.
    static constexpr unsigned maximumStepCount = 1000;
    SMILTime currentTime = std::min(m_lastUpdateTime, elapsed);
    for (unsigned step = 0; step < maximumStepCount; ++step) {
        SMILTime nextTime = SMILTime::unresolved();
        for (auto& animations : scheduledAnimations) {
            for (Ref animation : animations)
                nextTime = std::min(nextTime, animation->nextIntervalChangeTime(currentTime));
        }
        if (nextTime > elapsed) {
            // All changes so far are applied. notifyIntervalsChanged() starts the timer again for later ones.
            m_timer.stop();
            break;
        }

        currentTime = std::max(currentTime, nextTime);
        for (auto& animations : scheduledAnimations) {
            for (Ref animation : animations) {
                if (animation->nextIntervalChangeTime(currentTime) <= currentTime)
                    animation->updateInterval(currentTime);
            }
        }
    }

    for (auto& animations : scheduledAnimations) {
        for (Ref animation : animations)
            animation->updateInterval(elapsed);
    }
    m_lastUpdateTime = elapsed;
}

void SMILTimeContainer::updateAnimations(SMILTime elapsed, bool seekToTime)
{
    ASSERT(Page::nonUtilityPageCount());
    if (!Page::nonUtilityPageCount())
        return;

    // Don't mutate the DOM while updating the animations.
    EventQueueScope scope;

    // One snapshot for the whole frame: progressing an animation can run script, which may
    // schedule() or unschedule() and invalidate m_scheduledAnimations. See webkit.org/b/212192.
    auto scheduledAnimations = copyToVector(m_scheduledAnimations.values());

    // Connect every animation and update every interval before progressing any animation. This can add
    // instance times to another animation, but cannot run script, so the snapshot stays valid.
    for (auto& animations : scheduledAnimations) {
        for (Ref animation : animations) {
            if (!animation->hasConditionsConnected())
                animation->connectConditions();
        }
    }

    if (seekToTime) {
        for (auto& animations : scheduledAnimations) {
            for (Ref animation : animations)
                animation->seekInterval(elapsed);
        }
        m_lastUpdateTime = elapsed;
    }

    // Every interval must be up to date before sorting. An animation whose interval only restarts at
    // (or before) the current time -- e.g. a sync-base dependent that just gained a new, later begin
    // time -- must be sorted using that new interval, otherwise a lower-priority animation could
    // incorrectly win the sandwich and its result would be applied last.
    updateIntervals(scheduledAnimations, elapsed);

    Vector<Ref<SVGSMILElement>> animationsToApply;
    SMILTime earliestFireTime = SMILTime::unresolved();

    for (auto& animations : scheduledAnimations) {
        // Sort according to priority. Elements with later begin time have higher priority.
        // In case of a tie, document order decides.
        // FIXME: This should also consider timing relationships between the elements. Dependents
        // have higher priority.
        sortByPriority(animations, elapsed);

        RefPtr<SVGSMILElement> firstAnimation;
        for (Ref animation : animations) {
            ASSERT(animation->timeContainer() == this);
            ASSERT(animation->targetElement());
            ASSERT(animation->hasValidAttributeName());

            if (animation->isDisabledByConditionalProcessing())
                continue;

            // Results are accumulated to the first animation that animates and contributes to a particular element/attribute pair.
            if (!firstAnimation) {
                if (!animation->hasValidAttributeType())
                    continue;
                firstAnimation = animation.copyRef();
            }

            // This will calculate the contribution from the animation and add it to the resultsElement.
            if (!animation->progress(elapsed, *firstAnimation) && firstAnimation == animation.ptr())
                firstAnimation = nullptr;

            SMILTime nextFireTime = animation->nextProgressTime();
            if (nextFireTime.isFinite())
                earliestFireTime = std::min(nextFireTime, earliestFireTime);
        }

        if (firstAnimation)
            animationsToApply.append(firstAnimation.releaseNonNull());
    }

    // Apply results to target elements.
    for (auto& animation : animationsToApply)
        animation->applyResultsToTarget();

    startTimer(elapsed, earliestFireTime, animationFrameDelay());
}

}
