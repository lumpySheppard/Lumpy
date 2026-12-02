"use strict";
// The menu bar panel: what is running, what is plugged in, a few
// numbers, and a way into the app. LAM.app shows it in a popover.

const token = new URLSearchParams(location.hash.slice(1)).get("t") || "";
const native = window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.lumpy;
const $ = (s) => document.querySelector(s);
const esc = (s) => String(s ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));

const pending = new Map();
let nextReq = 1;
window.lumpyNative = { resolve(id, value) { const p = pending.get(id); if (p) { pending.delete(id); p(value); } } };
function nativeCall(action, args = {}) {
  if (!native) return Promise.resolve(null);
  return new Promise((resolve) => { const id = nextReq++; pending.set(id, resolve); native.postMessage({ action, id, ...args }); });
}

async function api(path, opts = {}) {
  const res = await fetch(path, { ...opts, headers: { "X-Lumpy-Token": token, ...(opts.body ? { "Content-Type": "application/json" } : {}) }, body: opts.body ? JSON.stringify(opts.body) : undefined });
  const text = await res.text();
  let data = null;
  try { data = text ? JSON.parse(text) : null; } catch { data = text; }
  if (!res.ok) throw new Error((data && data.error) || res.statusText);
  return data;
}
function bytes(n) { if (!n) return "0 B"; const u = ["B", "KB", "MB", "GB", "TB", "PB"]; let i = 0; while (n >= 1000 && i < u.length - 1) { n /= 1000; i++; } return (i < 2 ? Math.round(n) : n.toFixed(n < 10 ? 2 : 1)) + " " + u[i]; }
function duration(s) { s = Math.max(0, Math.round(s)); if (s < 60) return s + "s"; if (s < 3600) return Math.floor(s / 60) + "m " + (s % 60) + "s"; return Math.floor(s / 3600) + "h " + Math.floor((s % 3600) / 60) + "m"; }
function clock(ts) { return new Date(ts * 1000).toLocaleTimeString(undefined, { hour: "2-digit", minute: "2-digit" }); }
const STATE = { running: ["info", "Running"], queued: ["", "Queued"], ok: ["ok", "Done"], cancelled: ["warn", "Cancelled"], error: ["bad", "Error"], failed: ["bad", "Problems"] };

const GLYPH = '<img class="brand-glyph" src="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAEAAAABACAYAAACqaXHeAAAc20lEQVR4nNWbabBl11Xff2vvfYY7vfm9fj1K1jw4ki1bAnkqDAmWcbDlsgPGgi/4AxQk2AWkSBWViVTFBSYVwlRJyqQIFexYMgTLRZBNMBjLstHQGtAsd2todfeb37vzPcPeKx/Oec/dLXWrJfKB7Krz5dxzz9nrv9dew3+vJbz6kPoKANa6dzsXfcA5+x5j7PUiMgVo/czfh6GAqGovBP9EWfq/LsviT70vv1H/bupn9Nw/vpoAhlrwKIp+NI6Tn7XWves8z/59Hup9eW+eZ79TFMUX6nt7su2Oc4WygBcxBxqNxu85F912xm++ft687pkoSP0lkTM/ubsgZ99TPfs/r3OE+sV290ZZFveMx+NPqIZT9X2/+9uZn7CAt9be3Gy2viRi9p/xoOV1DNVKkEpYJQSlLEvysiSUJecswhnDYIwljiOiyGGMRVVRrXbbGwBkb/6q4fRoNPyQ9/4BzgBh95UGCNbaW5rN9j0iMguUgLt4gSuhd19aek+W5XjvscbQ6bRYmptheX6Oxdlpplod4mlB05IiV3r9CRsbPVZWtlld2WRnpwcERCzNZhPnHCHsAldN+3UAUgJOVbdHo8Ft3vv7d2XeU2kRs9RqdR4VkaUanYtc9TPsiip5UZBlOWkSc/DQHJdfeZgrrryUy/cf4MbpgxycmaXVTElMAz08we8f42yCiqPwhl6v4PTpAU8+fZqHHnyaB7/9KM8+9R2KMieOU9I0rTVid1w0Ch6wqro2HPZvVA1ru/+2gG80Wl9xzv0gr2PlXyF4mTM/NcUNV1/C1Tcts3TJHO1Wm0Zrgbab4h/oAvsbbaIkxWmMXDKhPJjhohibJFjnUCI8DcbeMSxgdXXAE0ef4/98+S/52j1fY319jSRJSZJzgbioUQKuLMuvjsfD9wFWAJyLPtpoNO96vcKrKiEExvmEmVabWy69kpsuexPz+y3jA0PG7SYNm9JuLdFMFrjBz3Mk7ZA0UlwRw+UTykMZcdTEJhHWWQINCm0xViHDkRNhQ0wxFp578jh/8vm7+F+fu4vNzQ1arQ7GvG6bXAJuPB79k7IsviiANJvtb1trb6ayTq+p+rvI53kGAtfuO8I7Fo5wMG7iphpwpMAfHDGYaSJRi9l4gbS5xA3FEpcnHZJWkziLCFdl+CM5cdzExhZrHYEOk5AyEUMmMUYSrKaEEJN5ZZIVPPXIE/z33/xt7vnjP8HYiLTZREM4x8Ocd3jAeO8fGI0G32usde+y1t5U/3hRwqsq48mIZrPFTYev5xozR7w+hu6YaFRC30A/4MsJEy0ofI73JXnwqFfEA15RqX1dHXYpQsDgAS8WxGLUYnCIddgoJmm2uPLtb+EXfvc/8Uu/+1vMLS7Q7+0gRi52S1gAa+1N1rp3GefcB6nU/ny+6SzhQwhMsjH75pa5ZuEm/CBmrbvDZJIz6WYUG0NCH7QvlHnG2E/IfYYvMzKf44uAeiX4gLdF/WIQDSjgVSipLoPFEKMS4VVQBC+Cj2PKmRlu+omP88t3fY4bb72Vfq9bgXhxIATAOec+aKx176hvnld/qsBECcGTFRkHF5Y5EM8y2exSZgkjFTYnm0yGI8bbGX4jpxgL5SRj7EcUfowvJ4y1wJeeUAaCD7svRvEoimIJqpQSUKFaeXF4pNIKDENVesaSRTGSpCy99S188g/+G9/34dsZ9HtVvKvKa+AgANa6dxhjzA31zVe1JhWi1cpnRc7h+WWmfYP+xhaR3yH2Y7zvsO1zenmPfJyTbWbkvUAx8AzLIQM/IhQ5I5+T+RIpFbygKgihBgGCQqlKWc9R1Nag7Aof6IkwFKFQRYzFpQ3cgYPc8Vu/yff/2McYDnq1eOFC2mAAjDE3GBFpX2jVATQEsjzj4Nw+Or7BeGeIeBgOekSj00TZkLG0WdMR43xA0Z1QbELoQ56N2Sn7+CJjXJZMygItPVoavJQQAtTf8kHJELwoggEsgcpsT1B2NDAyhlIhIHiEHIM22+Szc3z4136Nd99eaQJS5T8X0gYRaRutBudeuwGOqjLJMxZn5piVNllvjEPwRUEZCjbKPrbYQQtPYQwbYcBkOKTcLCm2hXJc0Pc9RmWfrMgZ556QBdQHVEtUA1ohQKlCIYaAYDRGxVAoTBC2g2dgDCWVGQ8IOUJuLOOgmLSBzs/zoc/8Ktd97/cy6HdrEDgDiFdcarjg3leKIqfVaHKgMUfeGxKJIF4xeDwlBZ4tHRDCgGicE9uCnXzCZDMj2/Lkw5JeOWYQuhTlmFFR4rOA956gnqAB1UAISq6WUgJWLEJEiWGMsoOnKxBECAoBQ44hq4X3NSjECbL/AB/59V9jYXk/k8n4tQJFOW8UsWvxVeCymQOEbkGMQfICEwKmTrE9gREF3TBgK4Z2mFAubdHrjyjWPUWvpJ+P2cp7FPmQfjGhzAqCLyAEgnrQgFfIRAiiWGK8GEYa6KJsqSeIoVShxJBhyKQSvgR8bRM8oHFK5y1v5UP/+l+iZUHwtYadZ1wwjMqKjMOz+2nnCUmARoA4KNU0wNVBYwAGIWc1DDjpPK1LT7N21RbFSYduwnCYsZL1GBUDBuWYclQSygIfClQ9BE+ukBnFYAjqmCj0CWyrx0sVGxQIo1r4SS1wAMoQ9myFOouPYq76yEe45fbbGY0GyPnX+fyWvywLWmmTS1uX4cqUTtSiQUzTRKRYBI/BEEmESOWjt4oJjxUZ+fGUxuVbrLTbuJcSskHg1KTPdrlNPxsxGQR8Hii9x/tA4QvGqnjxgKMQw4DADoEM3dvvYwy5WHJVglRWqqw9iIqgtYFU58jbbd7zqZ9jenaOPJucVwdeAcBemFtmvGnxatp2mXbrCElykCSZI4k7NGxKg5gIcOqINK6DFstaPuL+rYiDz4wI1w3JV48QbQrdLGcz6zIa9xlkGT7z5LmnyDzjzDMsPD54vFjGqvTxjDWgcrbwhQpBKul9LTwiqAhelZLqEmeZf+uNvPPjHyPPs2qRXsUdvKoGlGVOqznNmxbeQhTtJ2ocJmodIuocIm4v4BpTxEmTRqOBmzXoVLUdHI5EYl4uMx471uLS3rNsHZxj/vh+onFge7jDJOvjQ0HkITaedtvRnGmSdtoYlzD0OX3NGeDxUu3xDCjF4lVA6uBJFSOCGEOohfeAoghK7AwmSXjbxz/GzPw8+XkM4hmZ366/FLIi46rD38NscgVd73BJidWUfCKEJODmFJ8o41bJ5tSEnhvQOu5Iv5PiS0MkJY/ngc6TGUs3P8P22tVctrZOum/AzvYG/3vrPrrFkMnjY1qLEVNzbQ5cfyVvfu87WTh4mG0Co3EOUUym1WYL1dTqnKFmm0SqyBFq4av81hKw6hEJzF13NW+57Qf5qz/8PHHaqJOm3ZdVLMlZiITgiVzMZQs34WWOtGVITI4GIUznZM0R2h4yau2wkuasuYzSBsbLOYtWSJ5pIKVgKHm41+DdzxwnuuoA8bHL2Tn2PF84/RBrw23ysqh9V/V9i2H/wUW+/6Pv4x9/6mdoXXoVG9s9xCUgYFFEAt4JEhm8QFDdIwClFtxoDZcGrBWkGXPDB9/PN7/wRXxZYozZo+wApNXqnIGAMMmGLM1eyvtu+CVKpmkkBpGMfnOb/sw63ak1VtqnWUleYKBraOhCPIIS4mdh/30d3IsNiqIgUVhIWyTLEc+MJ6xvbRG0xIpBdjk+2dU/KPIqMFrev8hP/Ydf5aaP3cHW2jbGNFFx+MhSpI7cQSm1BxAqM1kLbqiiSEGxElBf0H/peT77w3dw4qlnaLbaZ9mCV5Af3nsOLt5A3DyIuoQ4DnSbXboLTU53OrzQ6NNtJoS4CZpAqXtcce5gVA45GDuSl1PaudJtKk9u79AfdLFicLtE5+6WOwP+KHIYa1hd2eDf3/EJPrk+5N2f+Gl21raxjRbBKfgStQatYwbUY/D1FARTu7yAJ9cJORlhqcmlt97Ei08+Vc31jG+eBYCGgLHC8sIN0Jin1YwZTk9YnfG8NOV5vpmRuxlIM0iKyoR6D/4UqIcG9NLAFekOh/62zcbKHMd7XfqDXiU4F05XVRVfeuI4pgyB3/75T7Fw6FKueu/76Pa6aNysYjcJ9UmIx1BR7abOHjwFmeaMySgpSYwnTeDKW67jG78nhBCQM6zhWQD4UJAmU8zPX0U0Ow2LlpUFONYseT7NUdtEojk0MRA7kAb4FpQN4CQiIzpNJUwpAyn5zvOB7UGPyLrXxd+FEHDWMilLPvvLv8i/+cotaGrJdUIhFWfjRGrOWxAVlMCEgiE5Y/FEKIsUTJHRMgM61yzR7nSYZDlRFJ0HAF8wO3OEdOkg+aGYctGw3Uk5nXrUesQa1CWQRBBFFQDahnIG/D4WwymW4xPY2ZzVL06ztrGJjS6aqTkbBO9JkoTvPP0MX7/zD3jvJ3+Gfm8TNSlWBFWDYggEhlLSJSejJKVkSUsOMqZDRoynoSNa+1MW9y9w/LkXieNoL0OsAVDA4MtAe2aJ/MgMbl/McEY41QyMLYgY1EUQJ5XwcQymCToFYRbj52hNFmi6ZdzJF1l5pKSQDIe9YCx+wVEfD33rrjt550/9OCQBkRwvhhyhS8kmBbnmTFNwJTmHJGdKSkwdEjkKkAnJtGdh/zTHnt09K6kOW9yeRahDy2RuARbbMJtwqqOsxJV5URGI7XevKALbAmmDThHCFCvJNK3mpczcv8Bw/WvI6zpPejX5FWsMLz35NKsvPY257hBboc8Yw0ADQsE+ct5Exn4K2lRepEAp6rTJ43EaaCUlC0vtPVmpXaE7A2gAkulp4rkW2VTCegOKSEESkBjspBI+ceBisGOQFGiANiniabodgzz3FHk+QmLzhtT/TACMswwHfV44fpSZ62P62mNGhcso2U/J1N5GgCFVomYpadbqn2ggoQCXMTtlz3h3JbM7d35JMyFuOXoNizYsCzU7M7KWYeIQV6++i8DEqElBmlgyFsoxkYsZrOV4PCL2zHOzNzRk19htnuQaVtDQo2MMcW3JPWA0kGhJohMSxiQ6IRZPBMRaB1CiNJKzeV/VV4kDjBPShqGTOq6xwpooA+MYWsPpSJhEAjaCKAbJQXKcTJjWjJZJsa4Frelz3e0bB6Deq53BCkd2nmIn8ySxJbWBhilpGEikJNacSDKcUaxxGBNhcJjaBhXiMXszukAgFHxOMxai2JAKCELLCr3YYKwht5bMxWQ2pik5ieQ0JSENBYlmzLpZugsHeL6e/t8VBg0KRFzVeJG5rqFBQjsEUueIIotzghXBGsWIIhIhYuosT1ENiIIJSp6V58r/SgDyYY+mlBRUXNyiE2YcZE65OhFSGxg6y8QqTaNECFFwlbvBMR8Sjl9/LQ+Yv7P2IyKUvmRmepZrZ4Y0un9L0ugQmTZWmjgibHCIrfgAiBBxYBSVAEZBDSiUk4LuzvgV3zgrGwSY7GyQhCpp6DhD0ynBgY2U1AawQimBIILB4VQQNTgEa2Oiccm1b7+Z+eUFVle3cda+YUNogOADNx5cYva5axmtjmnMg3QsttGARoSmBkkUiUFdQnACLqBWqzMgMaiWDAcZ6+sDzmUA9uIAVTAidNdW8KMe6dwiOMU7EAfGAdaCMcQW1BikVi8rFZVlxWKLktkrruYtP/Q+/uyzf4hEEeo9b2SoVsTGB5YvQZ+YxkzNIjMRoZVQNCNsZJEowkYO6wwSOSQCiYCksmdEBu9KeptdVk6OK/JkLxs8Mw5QcC5ie/00/Y0VDl5yORIJ3inqBLW2IiPEU+mcBwVrTM0GQWRqJjkb849+/pM8+KdfYXN1myg6s7jhIldfhCwvuPbApTSHSzzwsGdf07A4p7QXFTun2OmASZSQgk8NYgxiouoc0RhULGIMimfl5ICV1T6RO1Mj9bv6oKrYKGLU77PxwjMkBmKjOAGDYkWxRrG2Jr/EEDuLcxbrLC6qtMPEjrKYsO+Ky/nxz/wKlor7M/bij7FFhMJ7FpZb7ItnuPflVR4a9HhgZcx9z2U89FjB8aOGlaMp3cdT8mdi/DEDJw1sGKQn6BjKQimDR1V59vQK/WGfyLmzbNNZRtBI5SiOPXY/N9/+Y5ikUU3cgTrA1IpjBWMtIoIgVZWBVySyldsySr+3xa13fIS83+Wz/+xfkU0ykkYK4czDl7OFFmqSo8iJ7CzvmINOusqjz8FiOmbOzLGvbDNfBKbHSrvnaTY9nemUdjOmExvaiSNtOOKGYFoWmgGfFhx95nlQrTQinOEGz5yHakU1PfXQfYy210g6RzAWglGMAbVShbcGVKpnjZgqjXYCKvigSKTEsWUwXuf7fvoOFi5Z5n/84qc59uSzAJXGWFMTlaCh4iG8eiyO+TdfzfviHR56SHjbdM6VbsDDw5LtWFl3ypKWzBlPR0qmtKTtS9JxQtqIaSYl7XFEK4lo92LSCLrRkL956tkqn9nd8WcnQ98FIE5SXj72HC/+7YNcfeQQYg02EoKtPAq2iiGNGIRA0ICp84hdUJyrVEUkYrvY4Kr338q/fefvc/T3/4ivf+6rPPv4C/SHY/aYPCtMNdscnj7AJfF+Hja3sf7ev+BtJ/6SP1+b45ZokyXT4cQkZxgpA+2wSc60Tphlwqw26YSURpmQ5BFxHuFyS5paktjwVP84x1ZfJo7jV2jeK+IAax3ZZMyDf343177/NjAtgoA3gjhADEYVq1IVOFAVOqgqFoMzBlVfsbUqYB3DYod0KueHf+4Huf2fXsf2/cfoP/M83V6P4mTM/NYh2jsdTp6MeLZ3iv6Jh7nn/tu442PPcON/Xue+vMkB6ZGYnB6GTBOGZc7I9xjRoceYpkS0fcK0b9LSlAYRIy+4YPjr4w9TFgVxI35FWPYKADQEnIt44C/u4R8++zjTb3s7EsfVVlCthBdB8XVGoYRaeFMDIWKqo24CAcFaIfYTJroBOuHwFSmHr1hGZRr/yBzZ0SNsH+sxWB3RpMH+6TUOHT3BH112Bz95+6dZvzPlZTHM+AwvPYZymG5xCVn5HQo5wcR0SKXJTpyykw+ZkgbTpKTWMvFjHn7hcZyL6rT8bG68NmtnX3GS0N3e4pt3fg5LldigipPK4Hn1Na8ntQYbjEgVdooQ2D2gqIxqTE5bSpwtiYJixp7tobK9PaHndxjRJ25mLLUMi1HKvJ3h8sZzhLv3cc+RD3LrrVu0g6UvSlxmpPoiRQzr5few0d3P1mSdzewUW9k6q/k6pyYbnBiusmI2+PbpR9npdc9ggc6W9dWPxoLiooiv3/k5Vh45CmWJE0G0Wm1EqThZj5WKi0N97UXMXkFDEMFRkuJpiEcpiVRJbUma5MQJJNNC2vTEU8Ji0zIfOxajJvtSy9XjBzj+Z+/n0R+4gvcc2kHUMRElynboxN9m+N5HWFm6nM21t7M18myMTrKdnWJbT7POSdZY4eFjT1arf55g9Lxng3GU0NvZ4Z7f+I+YwYAiz6vCBam2AYR6KyiqvjqlQQj1CW6BIOpxeFoEnHoCQqxKbEfYqCSygp0qcc0C0wpMdWB/6pizEcvRFAem1znw3HHuffTjbH3Icm1rglchp6Sx0+NA/hjF7V/m9JsTBr334IslyqjLOHoZM7vD0yeO0e8PzuIALwoAkYqYTNIG3/rSl3jszi8gZYF4j6ivhbcEKh9WaUHlYqpT3OrgwhBICTRr7h6EiAJxBcbZKqhqTHDtCSYNuMWS/U3HYhSzL2mwHHe4vP0Ena93+HL2I7z0gQGpCwgw9j1a32zy4WdHXP3uO1n/gZNM5q8l6RymNe2Y5BOee+4kSZLUdul1aUD9owjGOu76lX/H1iNHCdkY6mMp1YDVUB9yVMLvVnd5UYx6UjxNPAmhOhBBcSGvAqYowliDTQrcTI6LQOdzpmeEA82YRRNzqNFkqSVcIUdxX3k7zy1+D+vXDFEVrCjb2Tq9ry/zo0cNb33zl3n5+59hfWaWqXiGxx5ZqxbTVKcv590Cu0HZmddZWyFJ2Fxd5fO/8M8pTp8iZDlSV+jYOnpTqM/nKuGDeiLKevUDhoAn4ABrQKIYcba6ohJmhjgH2vaYuZz9HcdSGrMcxxxuNFnubHBk5zjyzfczjK9hIlXQ1RDhqckJHnngIB/66jQ/MP4W9tITPPr4Gjs7Q6L4u6nO7sKec124RAYEDYFGs8WTf3M/X/zFf4HfXMePx0RiQHf3/W7RklJqxdHFBBIggb06IKOAsRhjEROgSh+Q6T6mqbjYEhZz2p3AgXbEQuQ4HMfsjxKONJ9i3wtK9OI7CSwCBquGhMBT5SrfeniJm+8/wtS9JzhxYo00TWrhL1gjIw4YAK9aKbaHXAikjSbf/NLdRI2Ej/76pylEiNNGVeIClesTxasnIlBlpCUOpVAPYhDq/EGqfEFsQEqHdMbITI6dWPxcjp1RFsbCyDvyIFzmYiZ2yMg8SRgdJjBLxBYRHgsEcnqzBXdvWp481SVJ4tcSfHcMXAj+MWPMO6j82vlTNlXSRpO/+p93kU8m/MhnPo0eWMbGCaGOJoJ6Ql3sGlMSS1VIVRUgW6SqfqyMpwTUghoLaQ7zXez6DL5ZwKIn3XHsoyQLAV8K+cSRyRqZU0ZOMaXFAqqe+fk5VtyIYyunSZL4PF0pZ40AmBDCYyaEcN+FnjwLg1CBcN+ffJn/8hM/ydrDj1JmI4qyQKXa52WtATGeEii04t6FqoxGZbegQVC7e+WEhZcxjRJrDH4hw87ktJs5B1o5i1JwEOVKybnMvsRyukPilCQS5vbP8AI9jq2dJnHJBdfwXFRCCPeZEPzdVDbsNf8p8l0Qnvr2/fzGR+/g4T/4PL7bZZyNmIQcJ4EUJacyionu1kPX3kIsQaoKUJU6zRZBZzeQmW4VW7SHhKUukcmYkhHLocdiyDginit0wEIYs3+qQbzY5PH+Cie3NkniBOSi22oMUIbg7zYhhHtDCEfrH16Tu6pAqGzC9uoa//VnPsXnf/qTnL7/QXTUxxUZ41CiAlN1uYogGK1O7gOWqimiCpnVAhIj8RDd9wLicoh6jBaeRxt9IsmZbeTsizMWNOewMyzPNDllJzy49hK98Zg0jvfmdhHDA4QQjoYQ7nWAel9+xpj4Li6SwxapvEOcJARVvvXHd/P4X36DW+74MDf+2A9x5LpDtFsWyCubYHfX36I4vMSUQSoiQDxiSvA7hMUXoR3BZkGIVxkurOJOzlflmBHsTAlfyyb81fYptscjYhfjXA3xxfcPKSDel58BdK9lJo6TrxhjLrpl5rvxQsWyFFmGD56p+Tne/v738H0ffBfX33QJs0sJcQpKgZWcWLo02CBhHac9nB9hizXEP0AxGaBPz+KfPEIxPMmgO2DnycM8cbzFX2zt8I2tDTZHw6qzzLrdIpd6US5K+BJwIYSv5nm21zJTN03JUhQlb6BpqgKh2n+yB4Q1jjdd+yZuuPVarrvlMo5ctcjSgYSpdkY76pPYdWLTxRQFUqyhkycY7+TsvCSs3j/Fi8ebPPzSkKMvTvjOxgSfF5Xgzp2hpq+rj26vaaooshtVda9pCnZbyMTcEsfxPfD62ubO2jk1EMH7qqWmHu1Om4XlaZb2tZmfT+h0lCTJEXKKyZB+N2dzQ1ldVdY3Svr9Aur8IY5MxfJy7h69aABqWXQ7z/PbVMNZbXO7Y7dr9OYoir4kIm+4cXJveqYGIwTKosT73WK2cwXYDUgrwsLailYzInVZzRv5OnBW46SeLoriQ6rhVRsnd0cNghxwLvo9Y8z/k9ZZ6i/JK4zVKyXbLZz6O5yqvaJ1NoRwT1kWn1DVC7bO7o69BmNj7I9aa3/WGPP/ZfN0COFe7/3vhOAvunn6zPt77fPGmHcbYz4gYt5jjLke+HvZPg/0QghPqIa/DiH8aQjhNdvn/y/2M108fbsU7AAAAABJRU5ErkJggg==" alt="">';

let state = null, jobs = [], lib = null, settings = null;

// Camera cards (by picture, "no backups here", or camera folders at the
// root) say when they are safe to format: every file checksummed with
// two verified copies elsewhere.
function isCard(d) {
  return (d.labels && (d.labels.icon === "card" || d.labels.noBackups)) || (d.topFolders || []).some((x) => ["DCIM", "PRIVATE", "CLIPS", "XDROOT", "BPAV", "M4ROOT", "AVCHD", "CONTENTS"].includes(x.toUpperCase()));
}
function backupOf(b, d) {
  if (!b || !b.files) return ["", ""];
  const backed = b.enough + b.short, likely = b.likely || 0;
  if (d && isCard(d) && !b.unknown && !likely && !b.none && !d.damaged) {
    if (b.minCopies >= 2) return ["full", "safe to format"];
    if (b.minCopies >= 1) return ["partial", "backed up once"];
  }
  if (backed >= b.files) return ["full", "verified"];
  if (likely && backed + likely >= b.files) return ["likely", "probably"];
  if (!backed && !likely) return ["none", "no backup"];
  return ["partial", `${Math.round((backed / b.files) * 100)}% backed up`];
}

function render() {
  const el = $("#mb");
  if (!state) return;
  const running = jobs.filter((j) => j.state === "running");
  const queued = jobs.filter((j) => j.state === "queued").reverse(); // oldest first: the order they will run
  const recent = jobs.filter((j) => j.state !== "running").slice(0, 1);
  const vols = state.drives.filter((d) => d.connected);
  const low = (d) => d.size > 0 && d.free < d.size * 0.1;
  const aw = state.awake || {}, pf = (settings && settings.prefs) || {}, n = (aw.drives || []).length;
  const typing = document.activeElement && document.activeElement.id === "mb-q";
  if (typing) findQ = document.activeElement.value;
  el.innerHTML = `
    <div class="mb-head">${GLYPH}<b>LAM</b><span class="hint">${esc(state.version || "")}</span></div>
    <div class="mb-sec mb-find"><input type="search" id="mb-q" placeholder="Where is a clip? Type part of its name" value="${esc(findQ)}" autocomplete="off"><div class="mb-hits" id="mb-hits">${findHTML()}</div></div>
    <div class="mb-sec mb-jobs">
      ${running.length ? running.map((j) => { const p = j.progress || {}; const pct = p.total ? Math.min(100, (p.done / p.total) * 100) : 0; const eta = p.rate > 0 && p.total > p.done ? duration((p.total - p.done) / p.rate) + " left" : "";
        return `<div class="mb-job"><div class="t"><span>${esc(j.title)}</span><span class="badge">${p.label ? esc(p.label) : "Running"}</span></div>
          <div class="bar"><i style="width:${pct.toFixed(1)}%"></i></div>
          <div class="s"><span><b>${pct.toFixed(0)}%</b></span><span>${bytes(p.done || 0)} of ${bytes(p.total || 0)}</span><span>${bytes(p.rate || 0)}/s</span><span>${eta}</span><button class="btn small" data-cancel="${j.id}">Cancel</button></div>
          ${p.current ? `<div class="cur">${esc(p.current)}</div>` : ""}</div>`; }).join("")
      : queued.length ? "" : recent.length ? recent.map((j) => { const [cls, label] = STATE[j.state] || ["", j.state]; return `<div class="mb-job"><div class="t"><span>${esc(j.title)}</span><span class="badge ${cls}">${label}${j.failures ? " · " + j.failures : ""}</span></div><div class="s"><span>${clock(j.ended || j.started)}</span>${j.params ? `<button class="btn small" data-again="${j.id}">Run again</button>` : ""}</div></div>`; }).join("")
      : `<div class="mb-empty">Nothing running</div>`}
      ${queued.map((j, i) => { const names = (j.needs || []).map((id) => { const d = state.drives.find((x) => x.id === id); return d ? d.title : id; });
        return `<div class="mb-next"><span class="n">${i ? "Then" : "Up next"}</span><span class="j">${esc(j.title)}<small>when ${esc(names.join(" and ") || "the drive")} is free</small></span><button class="x" data-cancel="${j.id}" title="Cancel">×</button></div>`; }).join("")}
    </div>
    <div class="mb-sec mb-stats"><span><b>${vols.length}</b> plugged in</span><i>·</i><span><b>${state.drives.length}</b> in the library</span><i>·</i><span><b>${lib ? lib.media.toLocaleString() : "…"}</b> clips</span></div>
    ${vols.length ? `<div class="mb-sec mb-drives">${vols.slice(0, 8).map((d) => { const [st, label] = backupOf(d.backups, d); return `<div class="mb-drive"><span class="sdot ${st || "none"}" title="${esc(label)}"></span><span class="n">${esc(d.title)}<small>${esc(label)}</small></span><span class="f ${low(d) ? "low" : ""}">${bytes(d.free)} free</span></div>`; }).join("")}${vols.length > 8 ? `<div class="mb-empty">and ${vols.length - 8} more</div>` : ""}</div>` : ""}
    <div class="mb-sec mb-awake">
      <label class="switch"><span class="w">☕ Keep drives awake${aw.on && n ? `<small>${n} drive${n === 1 ? "" : "s"}</small>` : aw.on ? `<small>none to keep</small>` : ""}</span><input type="checkbox" id="mb-awake" ${aw.on ? "checked" : ""}></label>
      <label class="switch ${aw.on ? "" : "dim"}" title="Runs caffeinate while LAM is open: the Mac won't idle-sleep, though the display still can"><span class="w">Mac too</span><input type="checkbox" id="mb-mac" ${pf.keepMacAwake ? "checked" : ""} ${aw.on ? "" : "disabled"}></label>
    </div>
    <div class="mb-foot">
      <span class="hint">${settings && settings.last && settings.last.ok ? "Status page · " + clock(Math.floor(new Date(settings.last.at).getTime() / 1000)) : state.agent && state.agent.startsWith("installed and running") ? "Auto-logging on" : "Logging while open"}</span>
      <button class="btn small" id="quit">Quit</button>
      <button class="btn small primary" id="open">Open LAM</button>
    </div>`;
  $("#open").onclick = () => nativeCall("openApp");
  const q = $("#mb-q");
  q.oninput = () => { findQ = q.value; clearTimeout(findT); findT = setTimeout(findClips, 250); };
  q.onkeydown = (e) => { if (e.key === "Escape") { q.value = ""; findQ = ""; findHits = []; render(); } };
  for (const b of el.querySelectorAll("[data-reveal]")) b.onclick = () => nativeCall("reveal", { path: b.dataset.reveal });
  if (document.activeElement !== q && findFocus) { q.focus(); q.setSelectionRange(q.value.length, q.value.length); }
  const pref = async (body) => { try { const p = await api("/api/prefs", { method: "PUT", body }); if (settings) settings.prefs = p; refresh(); } catch {} };
  $("#mb-awake").onchange = (e) => pref({ keepAwake: e.target.checked });
  $("#mb-mac").onchange = (e) => pref({ keepMacAwake: e.target.checked });
  $("#quit").onclick = () => nativeCall("quit");
  for (const b of el.querySelectorAll("[data-cancel]")) b.onclick = async () => { try { await api(`/api/jobs/${b.dataset.cancel}/cancel`, { method: "POST" }); } catch {} };
  for (const b of el.querySelectorAll("[data-again]")) b.onclick = () => nativeCall("openApp", { again: +b.dataset.again });
  nativeCall("resize", { height: Math.ceil(el.getBoundingClientRect().height) });
}

// The clip search: a few hits by name, each with the drive it is on
// and, when that drive is plugged in, a way into the Finder.
let findQ = "", findHits = [], findT = null, findFocus = false;
async function findClips() {
  findFocus = true;
  const t = findQ.trim();
  if (t.length < 2) { findHits = []; render(); return; }
  try { const r = await api(`/api/search?q=${encodeURIComponent(t)}`); if (findQ.trim() === t) { findHits = (r.files || []).slice(0, 6); render(); } } catch {}
}
function findHTML() {
  if (findQ.trim().length < 2) return "";
  if (!findHits.length) return `<div class="mb-empty">Nothing by that name in the library.</div>`;
  return findHits.map((h) => { const d = (state.drives || []).find((x) => x.id === h.DriveID); const live = d && d.connected;
    const dir = h.Path.includes("/") ? h.Path.slice(0, h.Path.lastIndexOf("/")) : "";
    return `<div class="mb-hit"><span class="sdot ${live ? "full" : "none"}"></span><span class="n">${esc(h.Path.split("/").pop())}<small>${esc(h.DriveName)}${dir ? " › " + esc(dir) : ""}</small></span>${live && d.mount ? `<button class="btn small" data-reveal="${esc(d.mount + "/" + h.Path)}">Finder</button>` : `<span class="f">${live ? "" : "unplugged"}</span>`}</div>`; }).join("");
}
async function refresh() {
  try {
    [state, jobs] = await Promise.all([api("/api/state"), api("/api/jobs")]);
    render();
  } catch (e) {
    $("#mb").innerHTML = `<div class="mb-empty">Can't reach LAM: ${esc(e.message)}</div>`;
  }
}
async function refreshSlow() {
  try { [lib, settings] = await Promise.all([api("/api/library"), api("/api/settings")]); render(); } catch {}
}
refresh();
refreshSlow();
setInterval(refresh, 2000);
setInterval(refreshSlow, 15000);
