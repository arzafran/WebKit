/*
 * Copyright (C) 2008-2024 Apple Inc. All rights reserved.
 * Copyright (C) 2013-2021 Google Inc. All rights reserved.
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
#include "SVGSMILElement.h"

#include "CSSPropertyNames.h"
#include "Document.h"
#include "DocumentPage.h"
#include "ElementAncestorIteratorInlines.h"
#include "Event.h"
#include "EventListener.h"
#include "EventNames.h"
#include "EventSender.h"
#include "FloatConversion.h"
#include "IdTargetObserver.h"
#include "LocalFrameView.h"
#include "NameValidation.h"
#include "NodeName.h"
#include "Page.h"
#include "SMILTimeContainer.h"
#include "SVGDocumentExtensions.h"
#include "SVGElementInlines.h"
#include "SVGElementTypeHelpers.h"
#include "SVGNames.h"
#include "SVGSVGElement.h"
#include "SVGURIReference.h"
#include "SVGUseElement.h"
#include "SVGVisitedElementTracking.h"
#include "TreeScopeInlines.h"
#include "XLinkNames.h"
#include <wtf/Borrow.h>
#include <wtf/MathExtras.h>
#include <wtf/RobinHoodHashSet.h>
#include <wtf/StdLibExtras.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/Vector.h>
#include <wtf/text/StringToIntegerConversion.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(SVGSMILElement);

static SMILEventSender& smilEventSenderSingleton()
{
    static NeverDestroyed<SMILEventSender> sender;
    return sender;
}

static const AtomString& indefiniteAtom()
{
    static NeverDestroyed<const AtomString> indefiniteValue("indefinite"_s);
    return indefiniteValue;
}

class ConditionEventListener final : public EventListener {
public:
    NODELETE static Ref<ConditionEventListener> create(SVGSMILElement* animation, SVGSMILElement::Condition* condition)
    {
        return adoptRef(*new ConditionEventListener(animation, condition));
    }

    bool operator==(const EventListener& other) const final;
    
    NODELETE void disconnectAnimation()
    {
        m_animation = nullptr;
    }

private:
    ConditionEventListener(SVGSMILElement* animation, SVGSMILElement::Condition* condition) 
        : EventListener(ConditionEventListenerType)
        , m_animation(animation)
        , m_condition(condition) 
    {
    }

    void handleEvent(ScriptExecutionContext&, Event&) final;

    WeakPtr<SVGSMILElement, WeakPtrImplWithEventTargetData> m_animation;
    SVGSMILElement::Condition* m_condition;
};

bool ConditionEventListener::operator==(const EventListener& listener) const
{
    if (auto* conditionEventListener = dynamicDowncast<ConditionEventListener>(listener))
        return m_animation == conditionEventListener->m_animation && m_condition == conditionEventListener->m_condition;
    return false;
}

void ConditionEventListener::handleEvent(ScriptExecutionContext&, Event& event)
{
    RefPtr animation = m_animation.get();
    if (!animation)
        return;

    if (m_condition->m_repeats >= 0) {
        RefPtr sourceElement = dynamicDowncast<SVGSMILElement>(event.target());
        if (!sourceElement || sourceElement->lastDispatchedRepeatIteration() != static_cast<unsigned>(m_condition->m_repeats))
            return;
    }

    animation->addInstanceTime(m_condition->m_beginOrEnd, animation->elapsed() + m_condition->m_offset);
}

class ConditionBaseObserver final : public IdTargetObserver {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(ConditionBaseObserver);
    WTF_OVERRIDE_DELETE_FOR_CHECKED_PTR(ConditionBaseObserver);
public:
    ConditionBaseObserver(const AtomString& baseID, SVGSMILElement& animation)
        : IdTargetObserver(protect(animation.treeScope())->idTargetObserverRegistry(), baseID)
        , m_baseID(baseID)
        , m_animation(animation)
    {
    }

private:
    void idTargetChanged(Element&) final
    {
        if (RefPtr animation = m_animation)
            animation->conditionBaseChanged(m_baseID);
    }

    const AtomString m_baseID;
    WeakPtr<SVGSMILElement, WeakPtrImplWithEventTargetData> m_animation;
};

SVGSMILElement::Condition::Condition(Type type, BeginOrEnd beginOrEnd, const AtomString& baseID, const AtomString& name, SMILTime offset, int repeats)
    : m_type(type)
    , m_beginOrEnd(beginOrEnd)
    , m_baseID(baseID)
    , m_name(name)
    , m_offset(offset)
    , m_repeats(repeats) 
{
}
    
SVGSMILElement::SVGSMILElement(const QualifiedName& tagName, Document& doc, const SVGPropertyRegistry& propertyRegistry)
    : SVGElement(tagName, doc, propertyRegistry)
    , m_attributeName(anyQName())
{
}

SVGSMILElement::~SVGSMILElement()
{
    clearResourceReferences();
    smilEventSenderSingleton().cancelEvent(*this);
    disconnectConditions();
    if (RefPtr timeContainer = m_timeContainer; timeContainer && m_targetElement && hasValidAttributeName())
        timeContainer->unschedule(this, protect(targetElement()).get(), m_attributeName);
}

void SVGSMILElement::clearResourceReferences()
{
    removeElementReference();
}

void SVGSMILElement::clearTarget()
{
    setTargetElement(nullptr);
}

void SVGSMILElement::buildPendingResource()
{
    clearResourceReferences();

    if (!isConnected()) {
        // Reset the target element if we are no longer in the document.
        setTargetElement(nullptr);
        return;
    }

    Ref treeScopeForReferences = treeScopeForSVGReferences();
    AtomString id;
    RefPtr<Element> target;
    auto& href = getAttribute(SVGNames::hrefAttr, XLinkNames::hrefAttr);
    if (href.isEmpty())
        target = parentElement();
    else {
        auto result = SVGURIReference::targetElementFromIRIString(href.string(), treeScopeForReferences);
        target = WTF::move(result.element);
        id = WTF::move(result.identifier);
    }
    RefPtr svgTarget = target && target->isConnected() ? dynamicDowncast<SVGElement>(*target) : nullptr;

    if (svgTarget != targetElement())
        setTargetElement(svgTarget.get());

    // Events count from the moment the element is in the document, even if the timeline has not begun.
    if (!m_conditionsConnected)
        connectConditions();

    if (!svgTarget) {
        // Do not register as pending if we are already pending this resource.
        if (treeScopeForReferences->isPendingSVGResource(*this, id))
            return;

        if (!id.isEmpty()) {
            treeScopeForReferences->addPendingSVGResource(id, *this);
            ASSERT(hasPendingResources());
        }
    } else
        svgTarget->addReferencingElement(*this);
}

bool SVGSMILElement::hasPresentationalHintsForAttribute(const QualifiedName& name) const
{
    // https://svgwg.org/svg2-draft/styling.html#PresentationAttributes
    if (name == SVGNames::fillAttr)
        return false;
    return StyledElement::hasPresentationalHintsForAttribute(name);
}

inline QualifiedName SVGSMILElement::constructAttributeName() const
{
    auto parseResult = NameValidation::parseQualifiedAttributeName(attributeWithoutSynchronization(SVGNames::attributeNameAttr));
    if (parseResult.hasException())
        return anyQName();

    auto [prefix, localName] = parseResult.releaseReturnValue();

    if (prefix.isNull())
        return { nullAtom(), localName, nullAtom() };

    auto namespaceURI = lookupNamespaceURI(prefix);
    if (namespaceURI.isEmpty())
        return anyQName();

    return { nullAtom(), localName, namespaceURI };
}

inline void SVGSMILElement::updateAttributeName()
{
    setAttributeName(constructAttributeName());
}

static void insertSortedAndUnique(Vector<SMILTimeWithOrigin>& list, SMILTimeWithOrigin time)
{
    ASSERT(std::is_sorted(list.begin(), list.end()));
    size_t position = std::lower_bound(list.begin(), list.end(), time) - list.begin();
    // The list is only ordered by time, so entries sharing this time are contiguous
    // starting at `position`. Skip the insertion if the same (time, origin) pair is
    // already present to keep repeated beginElementAt/endElementAt calls from ballooning
    // the list with duplicates.
    for (auto& existing : list.subspan(position)) {
        if (existing.time() != time.time())
            break;
        if (existing.hasSameOrigin(time))
            return;
    }
    list.insert(position, time);
}

static inline void clearTimesWithDynamicOrigins(Vector<SMILTimeWithOrigin>& timeList)
{
    timeList.removeAllMatching([] (const SMILTimeWithOrigin& time) {
        return time.originIsScript();
    });
}

void SVGSMILElement::clearInstanceTimesForRewind(SMILTime rewindTime)
{
    // SMIL 3.0, "Resetting element state": rewinding the time container replays it from zero,
    // which discards instance times created by DOM method calls. The begin of the current
    // interval is kept when the rewind lands inside the interval, so an active animation
    // stays active across the rewind.
    auto keptBegin = m_intervalBegin.isFinite() && m_intervalBegin <= rewindTime ? m_intervalBegin : SMILTime::unresolved();
    m_beginTimes.removeAllMatching([&](const SMILTimeWithOrigin& time) {
        return time.originIsScript() && time.time() != keptBegin;
    });
    clearTimesWithDynamicOrigins(m_endTimes);
}

void SVGSMILElement::reset()
{
    stopAnimation(protect(targetElement()).get());

    // seekInterval() still needs m_previousActiveState, m_previousIntervalBegin and m_lastRepeat.
    m_activeState = Inactive;
    m_isWaitingForFirstInterval = true;
    m_intervalBegin = SMILTime::unresolved();
    m_intervalEnd = SMILTime::unresolved();
    m_lastPercent = 0;
    m_nextProgressTime = 0;
    m_pendingRepeatIterations.clear();
    m_lastDispatchedRepeatIteration = 0;
    resolveFirstInterval(elapsed());
}

Node::NeedsPostConnectionSteps SVGSMILElement::insertionSteps(InsertionType insertionType, ContainerNode& parentOfInsertedTree)
{
    SVGElement::insertionSteps(insertionType, parentOfInsertedTree);
    if (!insertionType.connectedToDocument)
        return NeedsPostConnectionSteps::No;

    // Verify we are not in <use> instance tree.
    ASSERT(!isInShadowTree() || !is<SVGUseElement>(shadowHost()));

    updateAttributeName();

    RefPtr owner = ownerSVGElement();
    if (!owner)
        return NeedsPostConnectionSteps::No;

    m_timeContainer = owner->timeContainer();
    timeContainer()->setDocumentOrderIndexesDirty();

    // "If no attribute is present, the default begin value (an offset-value of 0) must be evaluated."
    if (!hasAttributeWithoutSynchronization(SVGNames::beginAttr))
        insertSortedAndUnique(m_beginTimes, SMILTimeWithOrigin());

    if (m_isWaitingForFirstInterval)
        resolveFirstInterval(elapsed());

    if (RefPtr timeContainer = m_timeContainer)
        timeContainer->notifyIntervalsChanged();

    return NeedsPostConnectionSteps::Yes;
}

void SVGSMILElement::postConnectionSteps()
{
    SVGElement::postConnectionSteps();
    buildPendingResource();
}

void SVGSMILElement::removingSteps(RemovalType removalType, ContainerNode& oldParentOfRemovedTree)
{
    if (removalType.disconnectedFromDocument) {
        clearResourceReferences();
        disconnectConditions();
        setTargetElement(nullptr);
        setAttributeName(anyQName());
        animationAttributeChanged();
        setInactive();
        m_timeContainer = nullptr;
    }

    SVGElement::removingSteps(removalType, oldParentOfRemovedTree);
}

bool SVGSMILElement::hasValidAttributeName() const
{
    return attributeName() != anyQName();
}

SMILTime SVGSMILElement::parseOffsetValue(StringView data)
{
    bool ok;
    double result = 0;
    auto parse = data.trim(isUnicodeCompatibleASCIIWhitespace<char16_t>);
    if (parse.endsWith('h'))
        result = parse.left(parse.length() - 1).toDouble(ok) * 60 * 60;
    else if (parse.endsWith("min"_s))
        result = parse.left(parse.length() - 3).toDouble(ok) * 60;
    else if (parse.endsWith("ms"_s))
        result = parse.left(parse.length() - 2).toDouble(ok) / 1000;
    else if (parse.endsWith('s'))
        result = parse.left(parse.length() - 1).toDouble(ok);
    else
        result = parse.toDouble(ok);
    if (!ok || !SMILTime(result).isFinite())
        return SMILTime::unresolved();
    return result;
}
    
SMILTime SVGSMILElement::parseClockValue(StringView data)
{
    if (data.isNull())
        return SMILTime::unresolved();

    auto parse = data.trim(isUnicodeCompatibleASCIIWhitespace<char16_t>);
    if (parse == indefiniteAtom())
        return SMILTime::indefinite();

    // SMIL Seconds must be 2DIGIT ("." DIGIT+)? per the spec.
    auto hasValidSecondsFormat = [](const StringView& seconds) {
        if (seconds.length() < 2 || !isASCIIDigit(seconds[0]) || !isASCIIDigit(seconds[1]))
            return false;
        if (seconds.length() > 2 && (seconds[2] != '.' || seconds.length() < 4))
            return false;
        return true;
    };

    double result = 0;
    size_t doublePointOne = parse.find(':');
    size_t doublePointTwo = doublePointOne != notFound ? parse.find(':', doublePointOne + 1) : notFound;
    if (doublePointOne != notFound && doublePointTwo != notFound) {
        // Full-clock-value: Hours ":" Minutes ":" Seconds ("." Fraction)?
        // Hours is DIGIT+ (one or more digits), Minutes and Seconds are 2DIGIT.
        if (!doublePointOne || doublePointTwo != doublePointOne + 3)
            return SMILTime::unresolved();
        auto hours = parseInteger<unsigned>(parse.left(doublePointOne));
        auto minutes = parseInteger<uint8_t>(parse.substring(doublePointOne + 1, 2));
        auto secondsString = parse.substring(doublePointTwo + 1);
        if (!hasValidSecondsFormat(secondsString))
            return SMILTime::unresolved();
        auto seconds = parseNumber(secondsString);
        if (!hours || !minutes || *minutes > 59 || !seconds || *seconds >= 60)
            return SMILTime::unresolved();
        result = static_cast<double>(*hours) * 60 * 60 + *minutes * 60 + *seconds;
    } else if (doublePointOne == 2 && doublePointTwo == notFound && parse.length() >= 5) {
        // Partial-clock-value: Minutes ":" Seconds ("." Fraction)?
        auto minutes = parseInteger<uint8_t>(parse.left(2));
        auto secondsString = parse.substring(3);
        if (!hasValidSecondsFormat(secondsString))
            return SMILTime::unresolved();
        auto seconds = parseNumber(secondsString);
        if (!minutes || *minutes > 59 || !seconds || *seconds >= 60)
            return SMILTime::unresolved();
        result = *minutes * 60 + *seconds;
    } else
        return parseOffsetValue(parse);
    if (!SMILTime(result).isFinite())
        return SMILTime::unresolved();
    return result;
}
    
bool SVGSMILElement::parseCondition(StringView value, BeginOrEnd beginOrEnd)
{
    auto parseString = value.trim(isUnicodeCompatibleASCIIWhitespace<char16_t>);
    
    double sign = 1.;
    size_t pos = parseString.find('+');
    if (pos == notFound) {
        pos = parseString.find('-');
        if (pos != notFound)
            sign = -1.;
    }
    StringView conditionString;
    SMILTime offset = 0;
    if (pos == notFound)
        conditionString = parseString;
    else {
        conditionString = parseString.left(pos).trim(isUnicodeCompatibleASCIIWhitespace<char16_t>);
        auto offsetString = parseString.substring(pos + 1).trim(isUnicodeCompatibleASCIIWhitespace<char16_t>);
        offset = parseOffsetValue(offsetString);
        if (offset.isUnresolved())
            return false;
        offset = offset * sign;
    }
    if (conditionString.isEmpty())
        return false;

    // SMIL accessKey() (accesskey() in SMIL 2 and later) is not supported. Reject it in any case,
    // so the rest of the list still applies.
    if (conditionString.startsWithIgnoringASCIICase("accesskey("_s))
        return false;

    // Find the first dot not preceded by a backslash. Per the SMIL specification,
    // dots in element IDs can be escaped with a backslash (e.g., "my\.anim.end").
    size_t dotPosition = 0;
    while (dotPosition != notFound) {
        dotPosition = conditionString.find('.', dotPosition);
        if (dotPosition == notFound || !dotPosition || conditionString[dotPosition - 1] != '\\')
            break;
        ++dotPosition;
    }

    StringView baseID;
    StringView nameView;
    if (dotPosition == notFound)
        nameView = conditionString;
    else {
        baseID = conditionString.left(dotPosition);
        nameView = conditionString.substring(dotPosition + 1);
    }
    if (nameView.isEmpty())
        return false;

    AtomString nameString;
    Condition::Type type;
    int repeats = -1;
    if (nameView.startsWith("repeat("_s) && nameView.endsWith(')')) {
        // FIXME: For repeat events we just need to add the data carrying TimeEvent class and fire the events at appropriate times (webkit.org/b/313717).
        auto parsedRepeat = parseInteger<unsigned>(nameView.substring(7, nameView.length() - 8));
        if (!parsedRepeat)
            return false;
        // FIXME: By assigning an unsigned to a signed, this can turn large integers into negative numbers.
        repeats = *parsedRepeat;
        nameString = eventNames().repeatEventEvent;
        type = Condition::Type::EventBase;
    } else if (nameView == "begin"_s || nameView == "end"_s) {
        if (baseID.isEmpty())
            return false;
        type = Condition::Type::Syncbase;
        nameString = nameView.toAtomString();
    } else {
        type = Condition::Type::EventBase;
        nameString = nameView.toAtomString();
    }
    
    // Remove backslash escapes from the element ID (e.g., "my\.anim" → "my.anim").
    auto resolvedBaseID = baseID.toString();
    if (resolvedBaseID.contains('\\'))
        resolvedBaseID = resolvedBaseID.impl()->replace("\\."_s, "."_s);

    m_conditions.append(Condition(type, beginOrEnd, AtomString { WTF::move(resolvedBaseID) }, WTF::move(nameString), offset, repeats));

    if (type == Condition::Type::EventBase && beginOrEnd == End)
        m_hasEndEventConditions = true;

    return true;
}

void SVGSMILElement::parseBeginOrEnd(StringView parseString, BeginOrEnd beginOrEnd)
{
    Vector<SMILTimeWithOrigin>& timeList = beginOrEnd == Begin ? m_beginTimes : m_endTimes;
    if (beginOrEnd == End)
        m_hasEndEventConditions = false;

    // Only instance times added through the DOM outlive the attribute value they were created with.
    timeList.removeAllMatching([](auto& time) {
        return !time.originIsScript();
    });

    // A time that is also in the list because of a DOM call must be kept, since the DOM one can be cleared.
    HashSet<double> parsedTimes;
    for (auto string : parseString.split(';')) {
        SMILTime value = parseClockValue(string);
        if (value.isUnresolved())
            parseCondition(string, beginOrEnd);
        else if (parsedTimes.add(value.value()).isNewEntry)
            timeList.append(SMILTimeWithOrigin(value, SMILTimeWithOrigin::ParserOrigin));
    }
    std::sort(timeList.begin(), timeList.end());
}

bool SVGSMILElement::isSupportedAttribute(const QualifiedName& attrName)
{
    static NeverDestroyed supportedAttributes = MemoryCompactLookupOnlyRobinHoodHashSet<QualifiedName> {
        SVGNames::beginAttr,
        SVGNames::endAttr,
        SVGNames::durAttr,
        SVGNames::repeatDurAttr,
        SVGNames::repeatCountAttr,
        SVGNames::minAttr,
        SVGNames::maxAttr,
        SVGNames::attributeNameAttr,
        SVGNames::hrefAttr,
        XLinkNames::hrefAttr,
    };
    return supportedAttributes.get().contains<SVGAttributeHashTranslator>(attrName);
}

void SVGSMILElement::attributeChanged(const QualifiedName& name, const AtomString& oldValue, const AtomString& newValue, AttributeModificationReason attributeModificationReason)
{
    SVGElement::attributeChanged(name, oldValue, newValue, attributeModificationReason);

    switch (name.nodeName()) {
    case AttributeNames::beginAttr:
        beginOrEndAttributeChanged(Begin, newValue);
        break;
    case AttributeNames::endAttr:
        beginOrEndAttributeChanged(End, newValue);
        break;
    case AttributeNames::onendAttr:
        setAttributeEventListener(eventNames().endEventEvent, name, newValue);
        break;
    case AttributeNames::onbeginAttr:
        setAttributeEventListener(eventNames().beginEventEvent, name, newValue);
        break;
    case AttributeNames::onrepeatAttr:
        setAttributeEventListener(eventNames().repeatEventEvent, name, newValue);
        break;
    default:
        break;
    }
}

void SVGSMILElement::beginOrEndAttributeChanged(BeginOrEnd beginOrEnd, const AtomString& value)
{
    disconnectConditions();
    m_conditions.removeAllMatching([&](auto& condition) {
        return condition.m_beginOrEnd == beginOrEnd;
    });
    parseBeginOrEnd(value, beginOrEnd);

    if (!isConnected())
        return;

    // Without the attribute, the default begin value is an offset of 0. insertionSteps() adds it otherwise.
    if (beginOrEnd == Begin && value.isNull())
        insertSortedAndUnique(m_beginTimes, SMILTimeWithOrigin());

    connectConditions();
    revalidateInterval(elapsed());
}

void SVGSMILElement::svgAttributeChanged(const QualifiedName& attrName)
{
    if (!isSupportedAttribute(attrName)) {
        SVGElement::svgAttributeChanged(attrName);
        return;
    }

    switch (attrName.nodeName()) {
    case AttributeNames::durAttr:
        m_cachedDur = invalidCachedTime;
        break;
    case AttributeNames::repeatDurAttr:
        m_cachedRepeatDur = invalidCachedTime;
        break;
    case AttributeNames::repeatCountAttr:
        m_cachedRepeatCount = invalidCachedTime;
        break;
    case AttributeNames::minAttr:
        m_cachedMin = invalidCachedTime;
        break;
    case AttributeNames::maxAttr:
        m_cachedMax = invalidCachedTime;
        break;
    case AttributeNames::attributeNameAttr:
        updateAttributeName();
        setInactive();
        break;
    case AttributeNames::hrefAttr:
    case AttributeNames::XLink::hrefAttr: {
        InstanceInvalidationGuard guard(*this);
        buildPendingResource();
        setInactive();
        break;
    }
    default:
        break;
    }
    animationAttributeChanged();
}

inline RefPtr<Element> SVGSMILElement::eventBaseFor(const Condition& condition)
{
    return condition.m_baseID.isEmpty() ? RefPtr<Element> { targetElement() } : protect(treeScope())->getElementById(condition.m_baseID);
}

void SVGSMILElement::connectConditions()
{
    if (m_conditionsConnected)
        disconnectConditions();
    m_conditionsConnected = true;
    for (auto& condition : borrow(m_conditions).get()) {
        if (!condition.m_baseID.isEmpty()) {
            m_conditionBaseObservers.ensure(condition.m_baseID, [&] {
                return makeUnique<ConditionBaseObserver>(condition.m_baseID, *this);
            });
        }
        connectCondition(condition);
    }
}

void SVGSMILElement::connectCondition(Condition& condition)
{
    if (condition.m_type == Condition::Type::EventBase) {
        ASSERT(!condition.m_syncbase);
        RefPtr eventBase = eventBaseFor(condition);
        if (!eventBase)
            return;
        ASSERT(!condition.m_eventListener);
        condition.m_eventBase = *eventBase;
        condition.m_eventListener = ConditionEventListener::create(this, &condition);
        eventBase->addEventListener(condition.m_name, *condition.m_eventListener);
        return;
    }

    ASSERT(!condition.m_baseID.isEmpty());
    RefPtr syncbase = dynamicDowncast<SVGSMILElement>(protect(treeScope())->getElementById(condition.m_baseID));
    condition.m_syncbase = syncbase;
    if (syncbase)
        syncbase->addTimeDependent(this);
}

void SVGSMILElement::disconnectConditions()
{
    if (!m_conditionsConnected)
        return;
    m_conditionsConnected = false;
    m_conditionBaseObservers.clear();
    for (auto& condition : borrow(m_conditions).get())
        disconnectCondition(condition);
}

void SVGSMILElement::disconnectCondition(Condition& condition)
{
    if (condition.m_type == Condition::Type::EventBase) {
        ASSERT(!condition.m_syncbase);
        if (!condition.m_eventListener)
            return;
        // The base ID or the target can refer to another element by now, so eventBaseFor() is no help here.
        if (RefPtr eventBase = std::exchange(condition.m_eventBase, nullptr))
            eventBase->removeEventListener(condition.m_name, protect(*condition.m_eventListener), { .capture = false });
        protect(condition.m_eventListener)->disconnectAnimation();
        condition.m_eventListener = nullptr;
        return;
    }

    if (RefPtr syncbase = std::exchange(condition.m_syncbase, nullptr))
        downcast<SVGSMILElement>(*syncbase).removeTimeDependent(this);
}

void SVGSMILElement::conditionBaseChanged(const AtomString& baseID)
{
    // This is called by an observer in m_conditionBaseObservers, so the observers have to stay.
    ASSERT(m_conditionsConnected);
    RefPtr newSyncbase = dynamicDowncast<SVGSMILElement>(protect(treeScope())->getElementById(baseID));
    bool syncbaseChanged = false;
    for (auto& condition : borrow(m_conditions).get()) {
        if (condition.m_baseID != baseID)
            continue;
        if (condition.m_type == Condition::Type::Syncbase && condition.m_syncbase != newSyncbase)
            syncbaseChanged = true;
        disconnectCondition(condition);
    }

    unsigned removedTimeCount = 0;
    if (syncbaseChanged) {
        // The times created by the intervals of the old syncbase do not apply to the new one.
        auto isFromOldSyncbase = [&](auto& time) {
            return time.syncbaseID() == baseID;
        };
        removedTimeCount += m_beginTimes.removeAllMatching(isFromOldSyncbase);
        removedTimeCount += m_endTimes.removeAllMatching(isFromOldSyncbase);
    }

    for (auto& condition : borrow(m_conditions).get()) {
        if (condition.m_baseID == baseID)
            connectCondition(condition);
    }

    if (removedTimeCount)
        revalidateInterval(elapsed());
}

void SVGSMILElement::setAttributeName(const QualifiedName& attributeName)
{
    if (RefPtr timeContainer = m_timeContainer; timeContainer && m_targetElement && m_attributeName != attributeName) {
        if (hasValidAttributeName())
            timeContainer->unschedule(this, protect(targetElement()).get(), m_attributeName);
        m_attributeName = attributeName;
        if (hasValidAttributeName())
            timeContainer->schedule(this, protect(targetElement()).get(), m_attributeName);
    } else
        m_attributeName = attributeName;

    // Only clear the animated type, if we had a target before.
    if (RefPtr targetElement = m_targetElement.get())
        stopAnimation(targetElement.get());
}

void SVGSMILElement::setTargetElement(SVGElement* target)
{
    RefPtr oldTarget = m_targetElement.get();

    if (RefPtr timeContainer = m_timeContainer; timeContainer && hasValidAttributeName()) {
        if (oldTarget)
            timeContainer->unschedule(this, oldTarget.get(), m_attributeName);
        if (target)
            timeContainer->schedule(this, target, m_attributeName);
    }

    // Element-relative conditions have to be connected to the new target.
    disconnectConditions();

    // If the animation state is not Inactive, always reset to a clear state before leaving the old target element.
    if (m_activeState != Inactive)
        endedActiveInterval();

    // Publish the new target before stopAnimation() below, which can run author script synchronously
    // (e.g. a <use> load event fired while reverting the old target's animated href). If script
    // re-enters setAttributeName()/setTargetElement() it must derive its schedule keys from a target
    // that matches what we just registered in the time container, otherwise the map desyncs and a
    // later unschedule() looks up a key that was never inserted.
    m_targetElement = target;

    // Clear values that may depend on the previous target.
    if (oldTarget)
        stopAnimation(oldTarget.get());
}

SMILTime SVGSMILElement::elapsed() const
{
    return m_timeContainer ? protect(m_timeContainer)->elapsed() : 0;
}

bool SVGSMILElement::isFrozen() const
{
    return m_activeState == Frozen;
}
    
SVGSMILElement::Restart SVGSMILElement::restart() const
{    
    static NeverDestroyed<const AtomString> never("never"_s);
    static NeverDestroyed<const AtomString> whenNotActive("whenNotActive"_s);
    const AtomString& value = attributeWithoutSynchronization(SVGNames::restartAttr);
    if (value == never)
        return RestartNever;
    if (value == whenNotActive)
        return RestartWhenNotActive;
    return RestartAlways;
}
    
SVGSMILElement::FillMode SVGSMILElement::fill() const
{   
    static NeverDestroyed<const AtomString> freeze("freeze"_s);
    const AtomString& value = attributeWithoutSynchronization(SVGNames::fillAttr);
    return value == freeze ? FillFreeze : FillRemove;
}
    
SMILTime SVGSMILElement::dur() const
{   
    if (m_cachedDur != invalidCachedTime)
        return m_cachedDur;
    const AtomString& value = attributeWithoutSynchronization(SVGNames::durAttr);
    SMILTime clockValue = parseClockValue(value);
    return m_cachedDur = clockValue <= 0 ? SMILTime::unresolved() : clockValue;
}

SMILTime SVGSMILElement::repeatDur() const
{    
    if (m_cachedRepeatDur != invalidCachedTime)
        return m_cachedRepeatDur;
    const AtomString& value = attributeWithoutSynchronization(SVGNames::repeatDurAttr);
    SMILTime clockValue = parseClockValue(value);
    m_cachedRepeatDur = clockValue <= 0 ? SMILTime::unresolved() : clockValue;
    return m_cachedRepeatDur;
}
    
// So a count is not really a time but let just all pretend we did not notice.
SMILTime SVGSMILElement::repeatCount() const
{    
    if (m_cachedRepeatCount != invalidCachedTime)
        return m_cachedRepeatCount;
    const AtomString& value = attributeWithoutSynchronization(SVGNames::repeatCountAttr);
    if (value.isNull())
        return SMILTime::unresolved();

    if (value == indefiniteAtom())
        return SMILTime::indefinite();
    bool ok;
    double result = value.string().toDouble(&ok);
    return m_cachedRepeatCount = (ok && result > 0 && std::isfinite(result)) ? result : SMILTime::unresolved();
}

SMILTime SVGSMILElement::maxValue() const
{    
    if (m_cachedMax != invalidCachedTime)
        return m_cachedMax;
    const AtomString& value = attributeWithoutSynchronization(SVGNames::maxAttr);
    SMILTime result = parseClockValue(value);
    return m_cachedMax = (result.isUnresolved() || result <= 0) ? SMILTime::indefinite() : result;
}
    
SMILTime SVGSMILElement::minValue() const
{    
    if (m_cachedMin != invalidCachedTime)
        return m_cachedMin;
    const AtomString& value = attributeWithoutSynchronization(SVGNames::minAttr);
    SMILTime result = parseClockValue(value);
    return m_cachedMin = (result.isUnresolved() || result < 0) ? 0 : result;
}
                 
SMILTime SVGSMILElement::simpleDuration() const
{
    return std::min(dur(), SMILTime::indefinite());
}

void SVGSMILElement::addInstanceTime(BeginOrEnd beginOrEnd, SMILTime time, SMILTimeWithOrigin::Origin origin)
{
    SMILTime elapsed = this->elapsed();
    if (elapsed.isUnresolved())
        return;
    addInstanceTime(beginOrEnd, SMILTimeWithOrigin(time, origin), elapsed);
}

void SVGSMILElement::addInstanceTime(BeginOrEnd beginOrEnd, SMILTimeWithOrigin time, SMILTime eventTime)
{
    insertSortedAndUnique(beginOrEnd == Begin ? m_beginTimes : m_endTimes, time);
    listChanged(beginOrEnd, eventTime);
}

SMILTime SVGSMILElement::findInstanceTime(BeginOrEnd beginOrEnd, SMILTime minimumTime, bool equalsMinimumOK) const
{
    std::span<const SMILTimeWithOrigin> list = beginOrEnd == Begin ? m_beginTimes : m_endTimes;
    if (list.empty())
        return beginOrEnd == Begin ? SMILTime::unresolved() : SMILTime::indefinite();

    // If an equal value is not accepted, return the next bigger item in the list, if any.
    auto predicate = [equalsMinimumOK](const SMILTimeWithOrigin& instanceTime, const SMILTime& time) {
        return equalsMinimumOK ? instanceTime.time() < time : instanceTime.time() <= time;
    };

    auto item = std::lower_bound(list.begin(), list.end(), minimumTime, predicate);

    if (item == list.end())
        return SMILTime::unresolved();

    // The special value "indefinite" does not yield an instance time in the begin list.
    if (item->time().isIndefinite() && beginOrEnd == Begin)
        return SMILTime::unresolved();

    return item->time();
}

SMILTime SVGSMILElement::repeatingDuration() const
{
    // Computing the active duration
    // http://www.w3.org/TR/SMIL2/smil-timing.html#Timing-ComputingActiveDur
    SMILTime repeatCount = this->repeatCount();
    SMILTime repeatDur = this->repeatDur();
    SMILTime simpleDuration = this->simpleDuration();
    if (!simpleDuration || (repeatDur.isUnresolved() && repeatCount.isUnresolved()))
        return simpleDuration;
    SMILTime repeatCountDuration = simpleDuration * repeatCount;
    return std::min(repeatCountDuration, std::min(repeatDur, SMILTime::indefinite()));
}

SMILTime SVGSMILElement::resolveActiveEnd(SMILTime resolvedBegin, SMILTime resolvedEnd) const
{
    // Computing the active duration
    // http://www.w3.org/TR/SMIL2/smil-timing.html#Timing-ComputingActiveDur
    SMILTime preliminaryActiveDuration;
    if (!resolvedEnd.isUnresolved() && dur().isUnresolved() && repeatDur().isUnresolved() && repeatCount().isUnresolved())
        preliminaryActiveDuration = resolvedEnd - resolvedBegin;
    else if (!resolvedEnd.isFinite())
        preliminaryActiveDuration = repeatingDuration();
    else
        preliminaryActiveDuration = std::min(repeatingDuration(), resolvedEnd - resolvedBegin);
    
    SMILTime minValue = this->minValue();
    SMILTime maxValue = this->maxValue();
    if (minValue > maxValue) {
        // Ignore both.
        // http://www.w3.org/TR/2001/REC-smil-animation-20010904/#MinMax
        minValue = 0;
        maxValue = SMILTime::indefinite();
    }
    return resolvedBegin + std::min(maxValue, std::max(minValue, preliminaryActiveDuration));
}

void SVGSMILElement::resolveInterval(bool first, SMILTime& beginResult, SMILTime& endResult) const
{
    // See the pseudocode in http://www.w3.org/TR/SMIL3/smil-timing.html#q90.
    SMILTime beginAfter = first ? -std::numeric_limits<double>::infinity() : m_intervalEnd;
    SMILTime lastIntervalTempEnd = std::numeric_limits<double>::infinity();

    // Defensively bound the walk: a malformed or non-advancing begin/end list must never spin
    // here indefinitely. Falling out leaves the interval unresolved.
    size_t currentIteration = 0;
    // Allow 4x the begin-time count for end-time refinement retries, but never fewer than 1M
    // iterations so small/empty lists driven by dynamic or event-based times aren't capped early.
    size_t maxIterations = std::max<size_t>(m_beginTimes.size() * 4, 1000000);
    while (true) {
        if (currentIteration++ >= maxIterations) [[unlikely]] {
            ASSERT_NOT_REACHED();
            break;
        }
        bool equalsMinimumOK = !first || m_intervalEnd > m_intervalBegin;
        SMILTime tempBegin = findInstanceTime(Begin, beginAfter, equalsMinimumOK);
        if (tempBegin.isUnresolved())
            break;
        SMILTime tempEnd = findInstanceTime(End, tempBegin, true);
        if (!m_endTimes.isEmpty()) {
            if ((first && tempBegin == tempEnd && tempEnd == lastIntervalTempEnd) || (!first && tempEnd == m_intervalEnd))
                tempEnd = findInstanceTime(End, tempBegin, false);
            if (tempEnd.isUnresolved() && !m_hasEndEventConditions)
                break;
        }
        tempEnd = resolveActiveEnd(tempBegin, tempEnd);
        if (!first || tempEnd > SMILTime() || (!tempBegin.value() && !tempEnd.value())) {
            beginResult = tempBegin;
            endResult = tempEnd;
            return;
        }

        beginAfter = tempEnd;
        lastIntervalTempEnd = tempEnd;
    }
    beginResult = SMILTime::unresolved();
    endResult = SMILTime::unresolved();
}
    
void SVGSMILElement::resolveFirstInterval(SMILTime eventTime)
{
    SMILTime begin;
    SMILTime end;
    resolveInterval(true, begin, end);
    ASSERT(!begin.isIndefinite());

    if (begin == m_intervalBegin && end == m_intervalEnd)
        return;

    m_intervalBegin = begin;
    m_intervalEnd = end;
    if (begin.isUnresolved())
        return;

    notifyDependentsIntervalChanged(eventTime);
    m_nextProgressTime = std::min(m_nextProgressTime, m_intervalBegin);

    if (RefPtr timeContainer = m_timeContainer)
        timeContainer->notifyIntervalsChanged();
}

bool SVGSMILElement::resolveNextInterval(SMILTime eventTime)
{
    SMILTime begin;
    SMILTime end;
    resolveInterval(false, begin, end);
    ASSERT(!begin.isIndefinite());
    
    if (!begin.isUnresolved() && begin != m_intervalBegin) {
        m_intervalBegin = begin;
        m_intervalEnd = end;
        notifyDependentsIntervalChanged(eventTime);
        m_nextProgressTime = std::min(m_nextProgressTime, m_intervalBegin);
        return true;
    }
    return false;
}

SMILTime SVGSMILElement::nextProgressTime() const
{
    return m_nextProgressTime;
}
    
void SVGSMILElement::listChanged(BeginOrEnd beginOrEnd, SMILTime eventTime)
{
    if (beginOrEnd == Begin)
        beginListChanged(eventTime);
    else
        endListChanged(eventTime);

    m_nextProgressTime = eventTime;
    if (RefPtr timeContainer = m_timeContainer)
        timeContainer->notifyIntervalsChanged();
}

void SVGSMILElement::beginListChanged(SMILTime eventTime)
{
    if (m_isWaitingForFirstInterval) {
        resolveFirstInterval(eventTime);
        return;
    }

    // Never resolve more than one interval when restart is 'never'.
    if (restart() == RestartNever)
        return;

    SMILTime newBegin = findInstanceTime(Begin, eventTime, true);
    if (!newBegin.isFinite())
        return;

    // If the current interval is still active and already contains the new begin
    // time, a potentially new interval will be picked up during the regular
    // interval update.
    if (newBegin >= m_intervalBegin && eventTime < m_intervalEnd)
        return;

    // Begin time changed, re-resolve the interval.
    SMILTime oldBegin = m_intervalBegin;
    m_intervalEnd = eventTime;
    resolveInterval(false, m_intervalBegin, m_intervalEnd);
    // The end list may have no time left for the new begin time.
    if (m_intervalBegin == oldBegin || !m_intervalBegin.isFinite())
        return;

    notifyDependentsIntervalChanged(eventTime);
}

void SVGSMILElement::endListChanged(SMILTime eventTime)
{
    if (m_isWaitingForFirstInterval) {
        resolveFirstInterval(eventTime);
        return;
    }

    // If we have no resolved interval, or the current interval already ends at or
    // before the indicated time, then a new 'end' instance time will have no effect.
    if (!m_intervalBegin.isFinite() || m_intervalEnd <= eventTime)
        return;

    SMILTime newEnd = findInstanceTime(End, m_intervalBegin, false);
    if (newEnd >= m_intervalEnd)
        return;

    newEnd = resolveActiveEnd(m_intervalBegin, newEnd);
    if (newEnd == m_intervalEnd)
        return;

    m_intervalEnd = newEnd;
    notifyDependentsIntervalChanged(eventTime);
}

void SVGSMILElement::revalidateInterval(SMILTime eventTime)
{
    if (m_isWaitingForFirstInterval)
        resolveFirstInterval(eventTime);
    else if (eventTime < m_intervalBegin) {
        // The next interval has not begun yet, so it can still be replaced or go away.
        if (restart() != RestartNever) {
            m_intervalEnd = eventTime;
            resolveInterval(false, m_intervalBegin, m_intervalEnd);
            if (m_intervalBegin.isFinite())
                notifyDependentsIntervalChanged(eventTime);
        }
    } else if (eventTime < m_intervalEnd) {
        // The begin of a running interval is fixed. If the end list has no time left for it, end it now.
        SMILTime newEnd = findInstanceTime(End, m_intervalBegin, false);
        newEnd = newEnd.isUnresolved() && !m_hasEndEventConditions ? m_intervalBegin : resolveActiveEnd(m_intervalBegin, newEnd);
        if (newEnd != m_intervalEnd) {
            m_intervalEnd = newEnd;
            notifyDependentsIntervalChanged(eventTime);
        }
    } else
        beginListChanged(eventTime);

    m_nextProgressTime = eventTime;
    if (RefPtr timeContainer = m_timeContainer)
        timeContainer->notifyIntervalsChanged();
}

void SVGSMILElement::checkRestart(SMILTime elapsed)
{
    ASSERT(!m_isWaitingForFirstInterval);
    ASSERT(elapsed >= m_intervalBegin);

    Restart restart = this->restart();
    if (restart == RestartNever)
        return;

    if (elapsed < m_intervalEnd) {
        if (restart != RestartAlways)
            return;
        SMILTime nextBegin = findInstanceTime(Begin, m_intervalBegin, false);
        if (nextBegin < m_intervalEnd) {
            m_intervalEnd = nextBegin;
            notifyDependentsIntervalChanged(elapsed);
        }
    }

    if (elapsed >= m_intervalEnd)
        resolveNextInterval(elapsed);
}

void SVGSMILElement::seekToIntervalCorrespondingToTime(SMILTime elapsed)
{
    ASSERT(!m_isWaitingForFirstInterval);
    ASSERT(elapsed >= m_intervalBegin);

    // Manually seek from interval to interval, just as if the animation would run regulary.
    // Defensively bound the walk so a non-advancing interval list can't spin here indefinitely.
    // Falling out simply stops seeking at the current interval.
    size_t currentIteration = 0;
    // Allow 4x the begin-time count for end-time refinement retries, but never fewer than 1M
    // iterations so small/empty lists driven by dynamic or event-based times aren't capped early.
    size_t maxIterations = std::max<size_t>(m_beginTimes.size() * 4, 1000000);
    while (true) {
        if (currentIteration++ >= maxIterations) [[unlikely]] {
            ASSERT_NOT_REACHED();
            return;
        }
        // Figure out the next value in the begin time list after the current interval begin.
        SMILTime nextBegin = findInstanceTime(Begin, m_intervalBegin, false);

        // If the 'nextBegin' time is unresolved (eg. just one defined interval), we're done seeking.
        if (nextBegin.isUnresolved())
            return;

        // If the 'nextBegin' time is larger than or equal to the current interval end time, we're done seeking.
        // If the 'elapsed' time is smaller than the next begin interval time, we're done seeking.
        if (nextBegin < m_intervalEnd && elapsed >= nextBegin) {
            // End current interval, and start a new interval from the 'nextBegin' time.
            m_intervalEnd = nextBegin;
            if (!resolveNextInterval(elapsed))
                break;
            continue;
        }

        // If the desired 'elapsed' time is past the current interval, advance to the next.
        if (elapsed >= m_intervalEnd) {
            if (!resolveNextInterval(elapsed))
                break;
            continue;
        }

        return;
    }
}

float SVGSMILElement::calculateAnimationPercentAndRepeat(SMILTime elapsed, unsigned& repeat) const
{
    SMILTime simpleDuration = this->simpleDuration();
    repeat = 0;
    if (simpleDuration.isIndefinite()) {
        repeat = 0;
        return 0.f;
    }
    if (!simpleDuration) {
        repeat = 0;
        return 1.f;
    }
    ASSERT(m_intervalBegin.isFinite());
    ASSERT(simpleDuration.isFinite());
    SMILTime activeTime = elapsed - m_intervalBegin;
    SMILTime repeatingDuration = this->repeatingDuration();

    // Clamp the page-controlled repeat count to prevent overflow.
    if ((elapsed >= m_intervalEnd && m_intervalEnd >= m_intervalBegin + repeatingDuration) || activeTime > repeatingDuration) {
        repeat = clampTo<unsigned>(repeatingDuration.value() / simpleDuration.value());
        if (repeat && !fmod(repeatingDuration.value(), simpleDuration.value()))
            --repeat;
    } else if (elapsed >= m_intervalEnd) {
        double iterations = (m_intervalEnd - m_intervalBegin).value() / simpleDuration.value();
        repeat = clampTo<unsigned>(iterations);
        if (repeat && iterations - repeat < std::numeric_limits<float>::epsilon())
            --repeat;
    } else
        repeat = clampTo<unsigned>(activeTime.value() / simpleDuration.value());

    double percent;
    if (elapsed >= m_intervalEnd || activeTime > repeatingDuration) {
        double lastActiveDuration = elapsed >= m_intervalEnd ? m_intervalEnd.value() - m_intervalBegin.value() : repeatingDuration.value();
        percent = lastActiveDuration / simpleDuration.value();
        percent = percent - floor(percent);
        if (percent < std::numeric_limits<float>::epsilon() || 1 - percent < std::numeric_limits<float>::epsilon())
            percent = 1.0f;
    } else {
        SMILTime simpleTime = fmod(activeTime.value(), simpleDuration.value());
        percent = simpleTime.value() / simpleDuration.value();
    }

    return narrowPrecisionToFloat(percent);
}
    
SMILTime SVGSMILElement::calculateNextProgressTime(SMILTime elapsed) const
{
    if (m_timeContainer && m_activeState == Active) {
        // If duration is indefinite the value does not actually change over time. Same is true for <set>.
        SMILTime simpleDuration = this->simpleDuration();
        if (simpleDuration.isIndefinite() || hasTagName(SVGNames::setTag)) {
            SMILTime repeatingDurationEnd = m_intervalBegin + repeatingDuration();
            // We are supposed to do freeze semantics when repeating ends, even if the element is still active. 
            // Take care that we get a timer callback at that point.
            if (elapsed < repeatingDurationEnd && repeatingDurationEnd < m_intervalEnd && repeatingDurationEnd.isFinite())
                return repeatingDurationEnd;
            return m_intervalEnd;
        } 
        return elapsed + m_timeContainer->animationFrameDelay();
    }
    return m_intervalBegin >= elapsed ? m_intervalBegin : SMILTime::unresolved();
}
    
SVGSMILElement::ActiveState SVGSMILElement::determineActiveState(SMILTime elapsed) const
{
    if (elapsed >= m_intervalBegin && elapsed < m_intervalEnd)
        return Active;

    return fill() == FillFreeze ? Frozen : Inactive;
}
    
bool SVGSMILElement::isContributing(SMILTime elapsed) const 
{ 
    // Animation does not contribute during the active time if it is past its repeating duration and has fill=remove.
    return (m_activeState == Active && (fill() == FillFreeze || elapsed <= m_intervalBegin + repeatingDuration())) || m_activeState == Frozen;
}
    
bool SVGSMILElement::isDisabledByConditionalProcessing() const
{
    // https://w3c.github.io/svgwg/svg2-draft/struct.html#ConditionalProcessing
    for (Ref element : lineageOfType<SVGElement>(*this)) {
        if (!element->isValid())
            return true;
    }
    return false;
}

void SVGSMILElement::dispatchTimingEventSoon(const AtomString& eventType)
{
    if (hasValidAttributeType() && !isDisabledByConditionalProcessing())
        smilEventSenderSingleton().dispatchEventSoon(*this, eventType);
}

void SVGSMILElement::dispatchRepeatEventSoon(unsigned repeat)
{
    if (!hasValidAttributeType() || isDisabledByConditionalProcessing())
        return;
    m_pendingRepeatIterations.append(repeat);
    smilEventSenderSingleton().dispatchEventSoon(*this, eventNames().repeatEventEvent);
}

SMILTime SVGSMILElement::nextIntervalChangeTime(SMILTime currentTime) const
{
    if (m_activeState == Active) {
        // beginListChanged() already replaced the running interval, because it was over.
        if (m_intervalBegin != m_previousIntervalBegin)
            return currentTime;
        SMILTime nextBegin = findInstanceTime(Begin, m_intervalBegin, false);
        return nextBegin < m_intervalEnd && restart() == RestartAlways ? nextBegin : m_intervalEnd;
    }
    return m_isWaitingForFirstInterval || currentTime < m_intervalEnd ? m_intervalBegin : SMILTime::unresolved();
}

void SVGSMILElement::updateInterval(SMILTime elapsed)
{
    ASSERT(m_timeContainer);

    bool wasActive = m_activeState == Active;
    if (!wasActive && elapsed < m_intervalBegin)
        return;

    SMILTime runningIntervalBegin = m_previousIntervalBegin;
    if (wasActive && m_intervalBegin == runningIntervalBegin) {
        // Sample before moving on to another interval. If the element freezes, it keeps this value.
        unsigned repeat = 0;
        m_lastPercent = calculateAnimationPercentAndRepeat(elapsed, repeat);
        if (repeat && repeat != m_lastRepeat)
            dispatchRepeatEventSoon(repeat);
        m_lastRepeat = repeat;
    }

    if (elapsed >= m_intervalBegin) {
        m_previousIntervalBegin = m_intervalBegin;
        if (m_isWaitingForFirstInterval) {
            m_isWaitingForFirstInterval = false;
            resolveFirstInterval(elapsed);
        }
        checkRestart(elapsed);
    }

    m_activeState = determineActiveState(elapsed);
    bool isActive = m_activeState == Active;
    bool didRestart = wasActive && isActive && m_intervalBegin != runningIntervalBegin;

    if (wasActive && (!isActive || didRestart))
        dispatchTimingEventSoon(eventNames().endEventEvent);
    if (wasActive && !isActive)
        endedActiveInterval();
    if (isActive && (!wasActive || didRestart)) {
        m_previousIntervalBegin = m_intervalBegin;
        m_lastRepeat = 0;
        dispatchTimingEventSoon(eventNames().beginEventEvent);
    }
}

void SVGSMILElement::seekInterval(SMILTime elapsed)
{
    ASSERT(m_timeContainer);

    // A seek does not run the intervals between the old and the new time. Only the difference between
    // the interval that was running before reset() and the one at the new time is reported.
    // reset() already stopped the animation, so progress() has to start it again.
    bool wasActive = std::exchange(m_previousActiveState, Inactive) == Active;
    SMILTime runningIntervalBegin = m_previousIntervalBegin;

    if (elapsed >= m_intervalBegin) {
        m_isWaitingForFirstInterval = false;
        resolveFirstInterval(elapsed);
        seekToIntervalCorrespondingToTime(elapsed);
    }
    if (elapsed >= m_intervalBegin) {
        checkRestart(elapsed);
        m_activeState = determineActiveState(elapsed);
        m_previousIntervalBegin = m_intervalBegin;
    }

    bool isActive = m_activeState == Active;
    bool isSameInterval = wasActive && isActive && m_intervalBegin == runningIntervalBegin;
    if (wasActive && !isSameInterval)
        dispatchTimingEventSoon(eventNames().endEventEvent);
    if (!isActive)
        return;
    if (!isSameInterval)
        dispatchTimingEventSoon(eventNames().beginEventEvent);

    // Coalesce the skipped iterations of the running interval into a single event, so that repeat(n)
    // conditions still resolve. Moving into the first iteration that repeats is not reported.
    unsigned repeat = 0;
    m_lastPercent = calculateAnimationPercentAndRepeat(elapsed, repeat);
    if (isSameInterval && repeat > 1 && repeat != m_lastRepeat)
        dispatchRepeatEventSoon(repeat);
    m_lastRepeat = repeat;
}

bool SVGSMILElement::progress(SMILTime elapsed, SVGSMILElement& firstAnimation)
{
    ASSERT(m_timeContainer);

    // The interval and the active state for this frame were resolved by updateInterval(), which runs
    // for every scheduled animation before they are sorted by priority.
    ActiveState oldActiveState = std::exchange(m_previousActiveState, m_activeState);
    bool animationIsContributing = isContributing(elapsed);

    if (animationIsContributing) {
        // Between two intervals, a frozen element holds the last value of the interval that ended.
        if (elapsed >= m_intervalBegin)
            m_lastPercent = calculateAnimationPercentAndRepeat(elapsed, m_lastRepeat);

        // Only start the animation of the lowest priority animation that animates and contributes to a particular element/attribute pair.
        if (this == &firstAnimation)
            startAnimation();

        if (std::exchange(m_needsAnimationRevalidation, false) || oldActiveState == Inactive)
            startedActiveInterval();

        updateAnimation(m_lastPercent, m_lastRepeat);
    }

    if (oldActiveState == Active && m_activeState == Inactive)
        stopAnimation(protect(targetElement()).get());

    m_nextProgressTime = calculateNextProgressTime(elapsed);
    return animationIsContributing;
}
    
void SVGSMILElement::notifyDependentsIntervalChanged(SMILTime eventTime)
{
    ASSERT(m_intervalBegin.isFinite());

    static NeverDestroyed<SVGVisitedElementTracking::VisitedSet> s_visitedSet;

    SVGVisitedElementTracking recursionTracking(s_visitedSet);
    if (recursionTracking.isVisiting(*this))
        return;

    SVGVisitedElementTracking::Scope recursionScope(recursionTracking, *this);

    for (Ref dependent : m_timeDependents)
        dependent->createInstanceTimesFromSyncbase(this, eventTime);
}
    
void SVGSMILElement::createInstanceTimesFromSyncbase(SVGSMILElement* syncbase, SMILTime eventTime)
{
    // FIXME: To be really correct, this should handle updating exising interval by changing 
    // the associated times instead of creating new ones.
    for (auto& condition : m_conditions) {
        if (condition.m_type == Condition::Type::Syncbase && condition.m_syncbase == syncbase) {
            ASSERT(condition.m_name == "begin"_s || condition.m_name == "end"_s);
            // No nested time containers in SVG, no need for crazy time space conversions. Phew!
            SMILTime time = 0;
            if (condition.m_name == "begin"_s)
                time = syncbase->m_intervalBegin + condition.m_offset;
            else
                time = syncbase->m_intervalEnd + condition.m_offset;
            if (!time.isFinite())
                continue;
            addInstanceTime(condition.m_beginOrEnd, SMILTimeWithOrigin(time, SMILTimeWithOrigin::ParserOrigin, condition.m_baseID), eventTime);
        }
    }
}
    
void SVGSMILElement::addTimeDependent(SVGSMILElement* animation)
{
    m_timeDependents.add(*animation);
    if (m_intervalBegin.isFinite())
        animation->createInstanceTimesFromSyncbase(this, elapsed());
}
    
void SVGSMILElement::removeTimeDependent(SVGSMILElement* animation)
{
    m_timeDependents.remove(*animation);
}

void SVGSMILElement::beginByLinkActivation()
{
    addInstanceTime(Begin, elapsed());
}

void SVGSMILElement::endedActiveInterval()
{
    clearTimesWithDynamicOrigins(m_beginTimes);
    clearTimesWithDynamicOrigins(m_endTimes);
}

void SVGSMILElement::dispatchPendingEvent(SMILEventSender* eventSender, const AtomString& eventType)
{
    ASSERT_UNUSED(eventSender, eventSender == &smilEventSenderSingleton());
    if (eventType == eventNames().repeatEventEvent && !m_pendingRepeatIterations.isEmpty())
        m_lastDispatchedRepeatIteration = m_pendingRepeatIterations.takeFirst();

    dispatchEvent(Event::create(eventType, Event::CanBubble::No, Event::IsCancelable::No));
}

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::ConditionEventListener)
    NODELETE static bool isType(const WebCore::EventListener& listener)
    {
        return listener.type() == WebCore::EventListener::ConditionEventListenerType;
    }
SPECIALIZE_TYPE_TRAITS_END()
