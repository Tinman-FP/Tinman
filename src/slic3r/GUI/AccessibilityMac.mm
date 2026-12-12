#import "Accessibility.hpp"

#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>

#include <wx/osx/private.h>
#include <wx/window.h>

// AppKit asks an element for its role, name, value and actions through the NSAccessibility getters. The
// role is fixed, so set_accessible() sets it with AppKit's setters. The rest follows the widget, so the
// view's class (wx's wxNSView) gets getters added at run time that answer from the wxWindow and the
// callbacks, and pass every other view of the class on to AppKit's implementation. Per-view state lives in
// an associated object. A native control only gets setters: overriding a getter on wx's button class, even
// with one that passes every call on, makes AppKit drop the title of every native button. Compiled
// without ARC.

@interface OrcaAccessible : NSObject
{
@public
    Slic3r::GUI::Accessible accessible;
}
@end

@implementation OrcaAccessible
@end

namespace {

char key_installed; // on a class: the getters were added
char key_accessible; // on a view: OrcaAccessible*

OrcaAccessible* accessible_of(id view) { return objc_getAssociatedObject(view, &key_accessible); }

// Null once the window is gone; AppKit can still ask about its view for a moment.
wxWindow* window_of(id view)
{
    wxWidgetImpl* impl = wxWidgetImpl::FindFromWXWidget(view);
    return impl != nullptr ? impl->GetWXPeer() : nullptr;
}

NSString* ns_string(const wxString& text) { return [NSString stringWithUTF8String:text.utf8_str()]; }

// The implementation that the method added to the view's class overrides.
template<class Fn> Fn inherited(id self, SEL sel, Fn ours)
{
    for (Class cls = object_getClass(self); cls != nil; cls = class_getSuperclass(cls))
        if (IMP imp = method_getImplementation(class_getInstanceMethod(cls, sel)); imp != (IMP) ours)
            return (Fn) imp;
    return nullptr; // not reached: methods are only added where NSView has them
}

// The window's own text, which a client shows as the title, as for a native button. A pop-up button's
// text is its value.
wxString title_of(OrcaAccessible* a, wxWindow* window)
{
    return a->accessible.value ? wxString() : Slic3r::GUI::accessible_label(window->GetLabel(), wxString());
}

NSString* ax_title(id self, SEL sel)
{
    OrcaAccessible* a      = accessible_of(self);
    wxWindow*       window = a != nil ? window_of(self) : nullptr;
    const wxString  title  = window != nullptr ? title_of(a, window) : wxString();
    return title.empty() ? inherited(self, sel, ax_title)(self, sel) : ns_string(title);
}

// The description: the name set by set_accessible_label(), else for an element without a title, such as an
// icon-only button, the first line of its tooltip.
NSString* ax_label(id self, SEL sel)
{
    NSString*       label  = inherited(self, sel, ax_label)(self, sel);
    OrcaAccessible* a      = accessible_of(self);
    wxWindow*       window = a != nil && label.length == 0 ? window_of(self) : nullptr;
    if (window == nullptr || !title_of(a, window).empty())
        return label;
    const wxString description = Slic3r::GUI::accessible_label(wxString(), window->GetToolTipText());
    return description.empty() ? label : ns_string(description);
}

id ax_value(id self, SEL sel)
{
    OrcaAccessible* a = accessible_of(self);
    if (a != nil && window_of(self) != nullptr) {
        if (a->accessible.checked)
            return @(a->accessible.checked());
        if (a->accessible.value)
            return ns_string(a->accessible.value());
    }
    return inherited(self, sel, ax_value)(self, sel);
}

BOOL ax_enabled(id self, SEL sel)
{
    wxWindow* window = accessible_of(self) != nil ? window_of(self) : nullptr;
    return window != nullptr ? window->IsEnabled() : inherited(self, sel, ax_enabled)(self, sel);
}

BOOL ax_press(id self, SEL sel)
{
    OrcaAccessible* a      = accessible_of(self);
    wxWindow*       window = a != nil && a->accessible.press ? window_of(self) : nullptr;
    if (window == nullptr)
        return inherited(self, sel, ax_press)(self, sel);
    if (!window->IsEnabled())
        return NO;
    // A click's handler may run a modal dialog, which must not block the client's request. A call still
    // pending when the window is destroyed is dropped with it.
    window->CallAfter(a->accessible.press);
    return YES;
}

// AppKit offers an action or attribute when the class implements its method; a view that registered no
// press or value has none.
BOOL ax_selector_allowed(id self, SEL sel, SEL selector)
{
    if (OrcaAccessible* a = accessible_of(self)) {
        if (selector == @selector(accessibilityPerformPress))
            return bool(a->accessible.press);
        if (selector == @selector(accessibilityValue))
            return a->accessible.checked || a->accessible.value;
    }
    return inherited(self, sel, ax_selector_allowed)(self, sel, selector);
}

void add_method(Class cls, SEL sel, IMP imp)
{
    if (Method method = class_getInstanceMethod([NSView class], sel))
        class_addMethod(cls, sel, imp, method_getTypeEncoding(method));
}

void install(Class cls)
{
    if (objc_getAssociatedObject(cls, &key_installed) != nil)
        return;
    objc_setAssociatedObject(cls, &key_installed, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    add_method(cls, @selector(accessibilityTitle), (IMP) ax_title);
    add_method(cls, @selector(accessibilityLabel), (IMP) ax_label);
    add_method(cls, @selector(accessibilityValue), (IMP) ax_value);
    add_method(cls, @selector(isAccessibilityEnabled), (IMP) ax_enabled);
    add_method(cls, @selector(accessibilityPerformPress), (IMP) ax_press);
    add_method(cls, @selector(isAccessibilitySelectorAllowed:), (IMP) ax_selector_allowed);
}

} // namespace

namespace Slic3r::GUI {

void set_accessible(wxWindow* window, Accessible accessible)
{
    NSView* view = window != nullptr ? (NSView*) window->GetHandle() : nil;
    if (view == nil)
        return;
    const AccessibleRoleNames names  = accessible_role_names(accessible.role);
    const bool                element = *names.role != '\0';
    [view setAccessibilityRole:element ? @(names.role) : nil];
    [view setAccessibilitySubrole:*names.subrole != '\0' ? @(names.subrole) : nil];
    // A native control is an element already, through its cell, with its own value and press.
    if ([view isKindOfClass:[NSControl class]])
        return;
    [view setAccessibilityElement:element];
    OrcaAccessible* a = nil;
    if (element) {
        install(object_getClass(view));
        a             = [[OrcaAccessible new] autorelease];
        a->accessible = std::move(accessible);
    }
    objc_setAssociatedObject(view, &key_accessible, a, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}

void set_accessible_label(wxWindow* window, const wxString& label)
{
    if (NSView* view = window != nullptr ? (NSView*) window->GetHandle() : nil)
        [view setAccessibilityLabel:label.empty() ? nil : ns_string(label)];
}

} // namespace Slic3r::GUI
