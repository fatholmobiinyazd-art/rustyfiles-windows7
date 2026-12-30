# گزارش دو مرحله‌ای بررسی سازگاری Classic

تاریخ بررسی: 2026-12-29

## مرحلهٔ اول — Windows 7 SP1، معماری ۳۲ بیتی

| کنترل | وضعیت در سورس/تنظیمات | نتیجه |
|---|---|---|
| خروجی ۳۲ بیتی | `MachineX86` و `static_assert(sizeof(void*) == 4)` | درست در تنظیمات؛ هنوز باینری ساخته نشده |
| نسخهٔ پایهٔ Win32 | `WINVER=0x0601` و `_WIN32_WINNT=0x0601` | با Windows 7 هم‌خوان است |
| Windows SDK | نسخهٔ 8.1 | مطابق توصیهٔ Microsoft برای هدف‌گیری Windows 7 |
| نسخهٔ PE subsystem | اسکریپت ساخت `/SUBSYSTEM:WINDOWS,6.01` | باید پس از ساخت با `dumpbin` تأیید شود |
| Compatibility manifest | شناسهٔ رسمی Windows 7 در `app.manifest` | در فایل manifest وجود دارد |
| رابط | Win32، Common Controls و Shell API | وابستگی به GPUI، DirectComposition، WinRT و WebView وجود ندارد |
| بارگذاری پوشه | خواندن و مرتب‌سازی در thread پس‌زمینه | برای جلوگیری از توقف رابط در فهرست‌کردن پوشه‌ها |
| توابع حساس بررسی‌شده | `CompareStringOrdinal` حداقل Vista و `SHFileOperationW` حداقل XP است | از نظر نسخهٔ API، از Win7 قدیمی‌ترند |
| Runtime | گزینهٔ `/MT` | هدف حذف وابستگی DLLهای جداگانهٔ MSVC/UCRT است؛ باید imports باینری بررسی شود |
| Shell icons / COM | `SHGetFileInfoW` در thread جداگانه با `OleInitialize` اجرا می‌شود | مطابق الزام COM این API در مسیر کد لحاظ شده است |
| نسخهٔ سیستم‌عامل | Windows 7 SP1 | شرط آزمون است؛ Windows 7 RTM هدف این بسته نیست |

**جمع‌بندی مرحلهٔ اول:** تنظیمات و APIهای استفاده‌شده در سورس برای Win7 SP1 انتخاب شده‌اند و مورد شناخته‌شده‌ای از APIهای مختص Windows 8/10 در کد نوشته‌شده دیده نشد. اما چون فایل اجرایی تولید و اجرا نشده، نتیجه فقط «بررسی ایستا» است و تأیید عملی Windows 7 محسوب نمی‌شود.

## مرحلهٔ دوم — Windows 10، معماری ۳۲ بیتی

| کنترل | وضعیت در سورس/تنظیمات | نتیجه |
|---|---|---|
| خروجی ۳۲ بیتی | همان پیکربندی `Win32` / `MachineX86` | مناسب برای Windows 10 x86 |
| رابط و کنترل‌ها | Win32 و Common Controls | در Windows 10 پشتیبانی می‌شوند |
| بارگذاری پوشه | خواندن و مرتب‌سازی پس‌زمینه | با معماری x86 سازگار است |
| فایل و Shell | `FindFirstFileW`، `SHFileOperationW`، `ShellExecuteW`، `SHGetFileInfoW` | APIهای موجود در Windows 10 |
| clipboard | `CF_HDROP` و `Preferred DropEffect` | از قالب‌های قدیمی و استاندارد Shell استفاده می‌کند |
| manifest | شناسایی Windows 7 تا Windows 10 و کنترل‌های v6 | در سیستم جدیدتر قابل استفاده است |
| Runtime | `/MT` | نیاز به DLL جداگانهٔ MSVC در خروجی هدف‌گذاری شده نیست؛ با `dumpbin` تأیید شود |
| وابستگی‌های مدرن حذف‌شده | GPUI، WinRT، DirectX، WebView و Velopack در این زیرپروژه استفاده نشده‌اند | سبک‌تر و ساده‌تر از مسیر پروژهٔ اصلی |

**جمع‌بندی مرحلهٔ دوم:** از نظر معماری و API، نسخهٔ x86 که برای Win7 هدف‌گذاری شده، برای Windows 10 نسخهٔ ۳۲ بیتی نیز انتخاب مناسبی است. با این حال اجرای عملی، سازگاری با درایورها/پوستهٔ نصب‌شده و عملیات فایل باید روی Windows 10 x86 آزمایش شود.

## محدودیت قطعی این بررسی

در محیط فعلی نه کامپایلر MSVC/Windows SDK و نه ماشین مجازی Windows 7 یا Windows 10 در دسترس بود. بنابراین هیچ ادعایی دربارهٔ «اجرای آزمایش‌شده» یا «تأیید نهایی دو سیستم‌عامل» مطرح نمی‌شود. مراحل لازم برای تکمیل آزمون در `README-fa.md` و `scripts/verify-build.cmd` ثبت شده‌اند.

## مراجع فنی

- Rust: تغییر حداقل نسخهٔ هدف‌های استاندارد Windows به Windows 10 و معرفی هدف‌های جداگانهٔ Win7: https://blog.rust-lang.org/2024/02/26/Windows-7.html
- Microsoft: حداقل نسخهٔ `CompareStringOrdinal` برابر Windows Vista: https://learn.microsoft.com/en-us/windows/win32/api/stringapiset/nf-stringapiset-comparestringordinal
- Microsoft: `SHGetFileInfoW` از Windows XP پشتیبانی می‌شود و نیازمند مقداردهی اولیهٔ COM است: https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shgetfileinfow
- Microsoft: `SHObjectProperties` از Windows XP پشتیبانی می‌شود: https://learn.microsoft.com/en-us/windows/win32/api/shlobj_core/nf-shlobj_core-shobjectproperties
- Microsoft: حداقل نسخهٔ `SHFileOperationW` برابر Windows XP: https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shfileoperationw
- Microsoft: `/MT` از `libucrt.lib` به‌صورت ایستا استفاده می‌کند: https://learn.microsoft.com/en-us/cpp/c-runtime-library/crt-library-features
- Microsoft: برای هدف‌گیری Windows 7 استفاده از Windows 8.1 SDK و مقدار `0x0601` برای `_WIN32_WINNT` توصیه شده است: https://learn.microsoft.com/en-us/cpp/build/reference/general-property-page-project?view=msvc-180
- Microsoft: گزینهٔ `/SUBSYSTEM` نسخهٔ حداقل سیستم‌عامل را در فایل اجرایی مشخص می‌کند: https://learn.microsoft.com/en-us/cpp/build/reference/subsystem-specify-subsystem?view=msvc-170
