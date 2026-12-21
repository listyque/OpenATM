/* EV_ABS ranges vary across the built-in ADC and USB pads. */
#ifndef OPENATM_MENU_AXIS_H
#define OPENATM_MENU_AXIS_H
struct menu_axis { int min,max,dir; long long repeat; };
static int axis_percent(int value,int min,int max)
{
    if(max<=min) return 0;
    if(value<=min) return -100;
    if(value>=max) return 100;
    return (int)(((long long)value-min)*200/((long long)max-min))-100;
}
static int axis_key(int axis,int sign)
{
    return axis==ABS_X ? (sign<0?KEY_LEFT:KEY_RIGHT) : (sign<0?KEY_UP:KEY_DOWN);
}
static int axis_move(struct menu_axis *a,int fd,int axis,int value,long long now)
{
    if(a->max<=a->min) {
        struct input_absinfo info;
        if(ioctl(fd,EVIOCGABS(axis),&info) || info.minimum>=info.maximum) return 0;
        a->min=info.minimum; a->max=info.maximum;
    }
    int v=axis_percent(value,a->min,a->max);
    int sign=v<=-48?-1:v>=48?1:(v>-28 && v<28)?0:a->dir;
    if(a->dir==sign) return 0;
    a->dir=sign;
    a->repeat=now+400;
    return sign ? axis_key(axis,sign) : 0;
}
static int axis_repeat(struct menu_axis *a,int axis,long long now)
{
    if(!a->dir || now<a->repeat) return 0;
    a->repeat=now+110;
    return axis_key(axis,a->dir);
}
#endif
