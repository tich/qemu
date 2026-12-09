# Fake V850 microcontroller on the SPI link (see v850fake.c's header comment).
system_ss.add(when: 'CONFIG_CCR', if_true: files(
  'v850fake.c',
  'v850fake_mod_cal.c',
  'v850fake_mod_pm.c',
  'v850fake_mod_hmi.c',
  'v850fake_mod_aqa.c',
  'v850fake_mod_keys.c',
  'v850fake_input.c',
))
