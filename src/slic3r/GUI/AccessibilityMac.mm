#import "Accessibility.hpp"

#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>

#include <wx/osx/private.h>
#include <wx/window.h>

// AppKit asks an element for its role, name, value and actions through the NSAccessibility getters. The
// role is fixed, so set_accessible() sets it with AppKit's setters. The rest follows the widget, so the
// view's class (wx's own: wxNSView for a widget Orca draws, wxNSButton for a bitmap toggle button) gets
// getters added at run time that answer from the wxWindow and the callbacks, and pass every other view of
// the class on to AppKit's implementation. A native button keeps its own value, enabled state and press,
// and gets only the name. Per-view state lives in an associated object. Compiled without ARC.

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

NSString* ax_label(id self, SEL sel)
{
    NSString*       label = inherited(self, sel, ax_label)(self, sel); // set by set_accessible_label()
    OrcaAccessible* a     = accessible_of(self);
    wxWindow*       window = a != nil && label.length == 0 ? window_of(self) : nullptr;
    if (window == nullptr)
        return label;
    // A pop-up button's label is its value.
    const wxString name = Slic3r::GUI::accessible_label(a->accessible.value ? wxString() : window->GetLabel(), window->GetToolTipText());
    return name.empty() ? label : ns_string(name);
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

void install(Class cls, bool native)
{
    if (objc_getAssociatedObject(cls, &key_installed) != nil)
        return;
    objc_setAssociatedObject(cls, &key_installed, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    add_method(cls, @selector(accessibilityLabel), (IMP) ax_label);
    if (native)
        return;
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
    // A native control is an element already, through its cell.
    const bool native = [view isKindOfClass:[NSControl class]];
    if (!native)
        [view setAccessibilityElement:element];
    [view setAccessibilityRole:element ? @(names.role) : nil];
    [view setAccessibilitySubrole:*names.subrole != '\0' ? @(names.subrole) : nil];
    OrcaAccessible* a = nil;
    if (element) {
        install(object_getClass(view), native);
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
