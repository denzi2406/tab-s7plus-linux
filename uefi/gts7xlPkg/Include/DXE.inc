  INF MdeModulePkg/Core/Dxe/DxeMain.inf
  INF MdeModulePkg/Universal/PCD/Dxe/Pcd.inf
  INF ArmPkg/Drivers/CpuDxe/CpuDxe.inf
  INF MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf
  INF MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf

  INF Binaries/gts7xl/QcomPkg/Drivers/TzDxe/ScmDxeLA.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/TzDxe/TzDxeLA.inf

  INF MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf
  INF MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf
  INF MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf
  INF MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf
  INF MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf
  INF EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf
  INF EmbeddedPkg/SimpleTextInOutSerial/SimpleTextInOutSerial.inf
  INF MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf
  INF EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf
  INF EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf
  INF MdeModulePkg/Universal/PrintDxe/PrintDxe.inf
  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf
  INF MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf
  INF MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf
  INF MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf
  INF MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf

  INF Binaries/gts7xl/QcomPkg/Drivers/EnvDxe/EnvDxe.inf

  INF ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf
  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf

  INF Binaries/gts7xl/QcomPkg/Drivers/ChipInfoDxe/ChipInfoDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/SmemDxe/SmemDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/ULogDxe/ULogDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/NpaDxe/NpaDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/CmdDbDxe/CmdDbDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/PwrUtilsDxe/PwrUtilsDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/RpmhDxe/RpmhDxe.inf
!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  INF Binaries/gts7xl/QcomPkg/Drivers/CPRDxe/CPRDxe.inf
!endif
  INF Binaries/gts7xl/QcomPkg/Drivers/PdcDxe/PdcDxe.inf

  INF MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf
  INF MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf
  INF FatPkg/EnhancedFatDxe/Fat.inf
  INF MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf

  INF Binaries/gts7xl/QcomPkg/Drivers/DALSYSDxe/DALSYSDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/ClockDxe/ClockDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/VcsDxe/VcsDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/HALIOMMUDxe/HALIOMMUDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/HWIODxe/HWIODxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/GpiDxe/GpiDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/I2CDxe/I2CDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/SPMIDxe/SPMIDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/SdccDxe/SdccDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/UFSDxe/UFSDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/TLMMDxe/TLMMDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/FeatureEnablerDxe/FeatureEnablerDxe.inf

!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  INF Binaries/gts7xl/QcomPkg/Drivers/DisplayDxe/DisplayDxe.inf
!else
  INF SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf
!endif

  INF Binaries/gts7xl/QcomPkg/Drivers/PlatformInfoDxe/PlatformInfoDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/ButtonsDxe/ButtonsDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/PmicDxe/PmicDxeLa.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/UsbPwrCtrlDxe/UsbPwrCtrlDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/AdcDxe/AdcDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/TsensDxe/TsensDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/LimitsDxe/LimitsDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/DDRInfoDxe/DDRInfoDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/UsbfnDwc3Dxe/UsbfnDwc3Dxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/XhciPciEmulationDxe/XhciPciEmulationDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/XhciDxe/XhciDxe.inf

  INF MdeModulePkg/Bus/Usb/UsbBusDxe/UsbBusDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbKbDxe/UsbKbDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassStorageDxe.inf

  INF Binaries/gts7xl/QcomPkg/Drivers/UsbMsdDxe/UsbMsdDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/UsbDeviceDxe/UsbDeviceDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/UsbConfigDxe/UsbConfigDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/UsbInitDxe/UsbInitDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/HashDxe/HashDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/CipherDxe/CipherDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/MacDxe/MacDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/RNGDxe/RngDxe.inf

  INF MdeModulePkg/Universal/BdsDxe/BdsDxe.inf

  INF Binaries/gts7xl/QcomPkg/Drivers/SamsungDxe/CcicDxe/CcicDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/SamsungDxe/MuicDxe/MuicDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/SamsungDxe/ChgDxe/ChgDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/SamsungDxe/SubPmicDxe/SubPmicDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/SamsungDxe/RedriverDxe/RedriverDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/PILDxe/PILDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/PILProxyDxe/PILProxyDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/SPSSDxe/SPSSDxe.inf
  INF Binaries/gts7xl/QcomPkg/Drivers/ShmBridgeDxe/ShmBridgeDxeLA.inf
