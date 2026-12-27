// SPDX-FileCopyrightText: 2026 goonmux contributors
// SPDX-License-Identifier: AGPL-3.0-only

// macOS-only bridge to Apple's Objective-C framework. No host reboot API.
#import <AppKit/AppKit.h>
#import <Virtualization/Virtualization.h>
#include <algorithm>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#if !defined(__arm64__)
#error "macOS guest tests require Apple silicon"
#endif

namespace {
NSURL *directory;
NSURL *kit;

[[noreturn]] void fail(NSString *message, NSError *error = nil) {
    fprintf(stderr, "goonmux VM: %s%s%s\n", message.UTF8String, error ? ": " : "",
            error ? error.description.UTF8String : "");
    exit(1);
}
NSURL *file(NSString *name) {
    return [directory URLByAppendingPathComponent:name];
}
bool exists(NSURL *url) {
    return [NSFileManager.defaultManager fileExistsAtPath:url.path];
}
void store(NSString *name, NSData *data) {
    NSError *error = nil;
    if (!data || ![data writeToURL:file(name) options:NSDataWritingWithoutOverwriting error:&error])
        fail(@"Cannot create VM metadata", error);
}
void checkSupport() {
    if (!VZVirtualMachine.isSupported) {
        NSError *why = nil;
        [[[VZVirtualMachineConfiguration alloc] init] validateWithError:&why];
        fail(@"VZVirtualMachine.isSupported = false. No VM was created", why);
    }
    puts("VZVirtualMachine.isSupported = true");
}
VZVirtualMachine *machine(VZMacOSConfigurationRequirements *requirements) {
    auto platform = [[VZMacPlatformConfiguration alloc] init];
    NSError *error = nil;
    NSUInteger cpus = 4;
    uint64_t ram = 6ULL << 30;
    if (requirements) {
        cpus = std::max(cpus, requirements.minimumSupportedCPUCount);
        ram = std::max(ram, requirements.minimumSupportedMemorySize);
        platform.hardwareModel = requirements.hardwareModel;
        platform.machineIdentifier = [[VZMacMachineIdentifier alloc] init];
        store(@"model", platform.hardwareModel.dataRepresentation);
        store(@"identifier", platform.machineIdentifier.dataRepresentation);
        store(@"resources", [[@(cpus).stringValue stringByAppendingFormat:@" %llu", ram]
                                dataUsingEncoding:NSUTF8StringEncoding]);
        auto aux = [[VZMacAuxiliaryStorage alloc] initCreatingStorageAtURL:file(@"aux")
                                                             hardwareModel:platform.hardwareModel
                                                                   options:0
                                                                     error:&error];
        if (!aux)
            fail(@"Cannot create auxiliary storage", error);
        platform.auxiliaryStorage = aux;
        int fd = open(file(@"disk.raw").fileSystemRepresentation, O_CREAT | O_EXCL | O_RDWR, 0600);
        if (fd < 0 || ftruncate(fd, 64LL << 30) != 0)
            fail(@"Cannot create the new 64 GiB sparse disk");
        close(fd);
    } else {
        for (NSString *name in @[ @"model", @"identifier", @"resources", @"aux", @"disk.raw" ]) {
            struct stat st{};
            if (lstat(file(name).fileSystemRepresentation, &st) || !S_ISREG(st.st_mode) ||
                st.st_uid != getuid() || st.st_nlink != 1)
                fail(@"Expected private regular VM files; refusing to open the disk");
        }
        auto hardware = [[VZMacHardwareModel alloc]
            initWithDataRepresentation:[NSData dataWithContentsOfURL:file(@"model")]];
        auto identity = [[VZMacMachineIdentifier alloc]
            initWithDataRepresentation:[NSData dataWithContentsOfURL:file(@"identifier")]];
        auto resources =
            [[NSString stringWithContentsOfURL:file(@"resources")
                                      encoding:NSUTF8StringEncoding
                                         error:&error] componentsSeparatedByString:@" "];
        if (!hardware.isSupported || !identity || resources.count != 2 ||
            !exists(file(@"disk.raw")) || !exists(file(@"aux")))
            fail(@"Incomplete or unsupported VM. Existing files left intact", error);
        cpus = [resources[0] integerValue];
        ram = [resources[1] longLongValue];
        platform.hardwareModel = hardware;
        platform.machineIdentifier = identity;
        platform.auxiliaryStorage = [[VZMacAuxiliaryStorage alloc] initWithURL:file(@"aux")];
    }
    auto config = [[VZVirtualMachineConfiguration alloc] init];
    config.platform = platform;
    config.bootLoader = [[VZMacOSBootLoader alloc] init];
    config.CPUCount = cpus;
    config.memorySize = ram;
    auto drive = [[VZDiskImageStorageDeviceAttachment alloc] initWithURL:file(@"disk.raw")
                                                                readOnly:NO
                                                                   error:&error];
    if (!drive)
        fail(@"Cannot open virtual disk", error);
    config.storageDevices =
        @[ [[VZVirtioBlockDeviceConfiguration alloc] initWithAttachment:drive] ];
    auto graphics = [[VZMacGraphicsDeviceConfiguration alloc] init];
    graphics.displays = @[ [[VZMacGraphicsDisplayConfiguration alloc] initWithWidthInPixels:1920
                                                                             heightInPixels:1200
                                                                              pixelsPerInch:144] ];
    config.graphicsDevices = @[ graphics ];
    config.keyboards = @[ [[VZUSBKeyboardConfiguration alloc] init] ];
    config.pointingDevices = @[ [[VZUSBScreenCoordinatePointingDeviceConfiguration alloc] init] ];
    // No guest network, host home, source tree or writable host mounts.
    auto share = [[VZVirtioFileSystemDeviceConfiguration alloc]
        initWithTag:VZVirtioFileSystemDeviceConfiguration.macOSGuestAutomountTag];
    auto folder = [[VZSharedDirectory alloc] initWithURL:kit readOnly:YES];
    share.share = [[VZSingleDirectoryShare alloc] initWithDirectory:folder];
    config.directorySharingDevices = @[ share ];
    if (![config validateWithError:&error])
        fail(@"Invalid virtual machine configuration", error);
    return [[VZVirtualMachine alloc] initWithConfiguration:config];
}
} // namespace

@interface Runner : NSObject <VZVirtualMachineDelegate, NSWindowDelegate, NSApplicationDelegate>
@property(strong) VZVirtualMachine *vm;
@property(strong) VZMacOSInstaller *installer;
@property(strong) NSWindow *window;
@property(strong) NSTimer *restartTimer;
@end

@implementation Runner
- (void)boot {
    self.vm = machine(nil);
    self.vm.delegate = self;
    auto rect = NSMakeRect(0, 0, 1120, 700);
    auto style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable |
                 NSWindowStyleMaskMiniaturizable;
    self.window = [[NSWindow alloc] initWithContentRect:rect
                                              styleMask:style
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    self.window.releasedWhenClosed = NO;
    self.window.delegate = self;
    self.window.title = @"goonmux – macOS test guest";
    auto control = [NSTitlebarAccessoryViewController new];
    control.layoutAttribute = NSLayoutAttributeRight;
    auto button = [NSButton buttonWithTitle:@"Restart Guest"
                                     target:self
                                     action:@selector(restartGuest:)];
    button.enabled = NO;
    [button sizeToFit];
    control.view = button;
    [self.window addTitlebarAccessoryViewController:control];
    auto view = [[VZVirtualMachineView alloc] initWithFrame:rect];
    view.virtualMachine = self.vm;
    view.capturesSystemKeys = YES;
    self.window.contentView = view;
    [self.window center];
    [self.window makeKeyAndOrderFront:nil];
    [self.window makeFirstResponder:view];
    if (@available(macOS 14.0, *)) {
        [NSApp activate];
    } else {
        [NSApp activateIgnoringOtherApps:YES];
    }
    [self.vm startWithCompletionHandler:^(NSError *error) {
      if (error)
          fail(@"macOS guest failed to start", error);
      button.enabled = YES;
      puts("Guest started. Use the guest's own Apple menu for Restart or Shut Down.");
    }];
}
- (void)install:(NSURL *)url {
    [VZMacOSRestoreImage
              loadFileURL:url
        completionHandler:^(VZMacOSRestoreImage *image, NSError *error) {
          dispatch_async(dispatch_get_main_queue(), ^{
            auto requirements = image.mostFeaturefulSupportedConfiguration;
            if (!requirements)
                fail(@"No matching macOS hardware model in the restore image", error);
            self.vm = machine(requirements);
            self.installer = [[VZMacOSInstaller alloc] initWithVirtualMachine:self.vm
                                                              restoreImageURL:url];
            puts("Installing macOS on the new virtual disk. Leave this terminal open.");
            [self.installer installWithCompletionHandler:^(NSError *installError) {
              if (installError)
                  fail(@"Installation failed. Existing disk preserved", installError);
              store(@"installed", [image.buildVersion dataUsingEncoding:NSUTF8StringEncoding]);
              self.installer = nil;
              self.vm = nil;
              dispatch_async(dispatch_get_main_queue(), ^{
                [self boot];
              });
            }];
          });
        }];
}
- (void)start:(NSString *)ipsw {
    if (exists(file(@"installed"))) {
        [self boot];
        return;
    }
    if (exists(file(@"model")) || exists(file(@"disk.raw")))
        fail(@"Incomplete VM. Move goonmux.vm aside before retrying");
    if (ipsw.length) {
        [self install:[NSURL fileURLWithPath:ipsw]];
        return;
    }
    auto dest = file(@"Restore.ipsw");
    if (exists(dest)) {
        [self install:dest];
        return;
    }
    puts("Looking up a supported macOS restore image through Apple Virtualization.framework...");
    [VZMacOSRestoreImage
        fetchLatestSupportedWithCompletionHandler:^(VZMacOSRestoreImage *image, NSError *error) {
          if (!image)
              fail(@"Cannot find a compatible restore image", error);
          printf("Downloading macOS %s from Apple to goonmux.vm/Restore.ipsw\n",
                 image.buildVersion.UTF8String);
          auto task = [NSURLSession.sharedSession
              downloadTaskWithURL:image.URL
                completionHandler:^(NSURL *tmp, NSURLResponse *response, NSError *downloadError) {
                  if (!tmp || downloadError ||
                      ([response isKindOfClass:NSHTTPURLResponse.class] &&
                       [(NSHTTPURLResponse *)response statusCode] != 200))
                      fail(@"Restore image download failed", downloadError);
                  NSError *moveError = nil;
                  if (![NSFileManager.defaultManager moveItemAtURL:tmp toURL:dest error:&moveError])
                      fail(@"Cannot save restore image", moveError);
                  dispatch_async(dispatch_get_main_queue(), ^{
                    [self install:dest];
                  });
                }];
          [task resume];
        }];
}
- (void)cancelRestart {
    [self.restartTimer invalidate];
    self.restartTimer = nil;
}
- (BOOL)windowShouldClose:(NSWindow *)window {
    [self cancelRestart];
    window.title = @"goonmux – Shut down from the guest Apple menu";
    NSError *error = nil;
    if (!self.vm.canRequestStop || ![self.vm requestStopWithError:&error])
        fprintf(stderr, "Shut down from the guest Apple menu first.\n");
    return NO;
}
- (void)restartTimedOut:(NSTimer *)timer {
    if (timer != self.restartTimer)
        return;
    [self cancelRestart];
    self.window.title = @"goonmux – Use the guest Apple menu → Restart";
    puts("Guest still running. Automatic restart canceled. Use Restart inside the guest.");
}
- (void)restartGuest:(NSButton *)sender {
    if (self.restartTimer)
        return;
    NSError *error = nil;
    if (!self.vm.canRequestStop || ![self.vm requestStopWithError:&error]) {
        self.window.title = @"goonmux – Use the guest Apple menu → Restart";
        fprintf(stderr, "Cannot request guest shutdown: %s. Use Restart inside the guest.\n",
                error ? error.localizedDescription.UTF8String : "unavailable");
        return;
    }
    // Acceptance only means the request was sent. Never force the VM off or
    // silently restart it on an unrelated shutdown after a canceled request.
    self.window.title = @"goonmux – Waiting for guest shutdown (60 s). Confirm in guest";
    self.restartTimer = [NSTimer scheduledTimerWithTimeInterval:60
                                                        target:self
                                                      selector:@selector(restartTimedOut:)
                                                      userInfo:nil
                                                       repeats:NO];
    puts("Waiting for guest shutdown. Confirm the shutdown in the guest if prompted.");
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
    return self.vm ? NSTerminateCancel : NSTerminateNow;
}
- (void)guestDidStopVirtualMachine:(VZVirtualMachine *)vm {
    if (vm != self.vm)
        return;
    if (self.restartTimer) {
        [self cancelRestart];
        [self.window orderOut:nil];
        self.window.contentView = nil;
        self.window = nil;
        self.vm = nil;
        dispatch_async(dispatch_get_main_queue(), ^{
          [self boot];
        });
        return;
    }
    puts("Guest shut down. Run make vm to start it again.");
    exit(0);
}
- (void)virtualMachine:(VZVirtualMachine *)vm didStopWithError:(NSError *)error {
    fail(@"Guest stopped unexpectedly", error);
}
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        umask(0077);
        if (argc < 2 || argc > 3 || (strcmp(argv[1], "check") && strcmp(argv[1], "start")))
            fail(@"Usage: goonmux-vm check | start [local.ipsw]");
        if (!strcmp(argv[1], "start") && exists([NSURL fileURLWithPath:@"ReMux.vm"]))
            fail(@"Existing VM found. Run make rename-project before starting the renamed VM");
        checkSupport();
        if (!strcmp(argv[1], "check"))
            return 0;
        kit = [[NSURL fileURLWithPath:@"build/vm-kit"
                          isDirectory:YES] URLByResolvingSymlinksInPath];
        if (!exists([kit URLByAppendingPathComponent:@"goonmux-check"]))
            fail(@"Run make vm-kit first");
        directory = [NSURL fileURLWithPath:@"goonmux.vm" isDirectory:YES];
        auto dir = "goonmux.vm";
        if (mkdir(dir, 0700) != 0 && errno != EEXIST)
            fail(@"Cannot create goonmux.vm");
        struct stat info{};
        if (lstat(dir, &info) || !S_ISDIR(info.st_mode) || info.st_uid != getuid() ||
            (info.st_mode & 0077))
            fail(@"Expected a private VM directory");
        int lock = open(file(@"lock").fileSystemRepresentation,
                        O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_RDWR, 0600);
        if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB))
            fail(@"VM directory busy");
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        static Runner *runner = [Runner new];
        NSApp.delegate = runner;
        NSString *ipsw = argc == 3 ? [NSString stringWithUTF8String:argv[2]] : @"";
        dispatch_async(dispatch_get_main_queue(), ^{
          [runner start:ipsw];
        });
        [NSApp run];
        return 0;
    }
}
