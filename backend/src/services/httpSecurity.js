import { timingSafeEqual } from "node:crypto";

export function dashboardAuth(config) {
  const user = config.dashboardUsername;
  const pass = config.dashboardPassword;
  if (!user || !pass || user.includes(":")) {
    throw new Error("Set DASHBOARD_USERNAME (without colon) and DASHBOARD_PASSWORD");
  }
  const expected = Buffer.from(`${user}:${pass}`, "utf8");
  return (req, res, next) => {
    const auth = req.headers.authorization || "";
    const supplied = auth.startsWith("Basic ") ? Buffer.from(auth.slice(6), "base64") : Buffer.alloc(0);
    if (supplied.length === expected.length && timingSafeEqual(supplied, expected)) return next();
    res.set("WWW-Authenticate", 'Basic realm="Smart Chili", charset="UTF-8"');
    res.set("Cache-Control", "no-store");
    return res.status(401).json({ error: "Authentication required" });
  };
}
