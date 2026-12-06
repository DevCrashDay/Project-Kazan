// In dnSpyEx: open TekkenOffline.dll > TekkenOffline > Cloud > On, right-click > Edit Method (C#),
// replace the method body with this, Compile. Every CloudScript handler is registered through
// here, so this one line routes the multiplayer ones through Online.Wrap.
private static void On(string name, Func<Ctx, object> h)
{
	Cloud.handlers[name] = Online.Wrap(name, h);
}
