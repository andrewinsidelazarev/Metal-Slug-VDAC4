// SPDX-License-Identifier: MIT
#pragma once
namespace mslug {
// Отрезок строк экрана сжатого по вертикали спрайта: height строк подряд, строка i берёт логическую строку
// источника sy + step*i (step любой: при сжатии до 50 % и меньше строки идут через одну-две). Кусок спрайта
// занимает логические строки [by, by+bh); reflect_y — кусок отражён по вертикали (данные снизу вверх).
// clip_row_run оставляет строки отрезка внутри куска: [t, d). Прямоугольник рисует их из данных куска:
// source_y — первая (нижняя по адресу) строка данных, mul — через сколько строк данных идут строки
// прямоугольника (раскладка с шагом mul*ширина), step — +1/-1/0, как у прямоугольника. Строка r прямоугольника
// (r от 0 до d-t-1) — строка данных source_y + mul*r (step +1), source_y + mul*(d-t-1-r) (step -1), source_y (0).
struct RowClip {int t,d,source_y,step;unsigned mul;};
constexpr int row_floor_div(int a,int b){return a>=0?a/b:-((-a+b-1)/b);}   // b > 0
constexpr int row_ceil_div(int a,int b){return a>=0?(a+b-1)/b:-((-a)/b);}  // b > 0
constexpr bool clip_row_run(int sy,int step,int height,int by,int bh,bool reflect_y,RowClip& out){
    int t=0,d=height;
    if(step>0){
        const int first=row_ceil_div(by-sy,step),last=row_floor_div(by+bh-1-sy,step)+1;
        t=first>t?first:t;d=last<d?last:d;
    }else if(step<0){
        const int m=-step,first=row_ceil_div(sy-(by+bh-1),m),last=row_floor_div(sy-by,m)+1;
        t=first>t?first:t;d=last<d?last:d;
    }else if(sy<by||sy>=by+bh)return false;
    if(t>=d)return false;
    const unsigned mul=step<0?unsigned(-step):step>0?unsigned(step):1u;
    const int first=sy+step*t,low=step<0?first+step*(d-t-1):first;
    const int rows=step?int(mul)*(d-t-1)+1:1;   // строк данных от нижней до верхней взятой
    out.t=t;out.d=d;out.mul=mul;
    out.source_y=reflect_y?bh-(low-by)-rows:low-by;
    out.step=step>0?(reflect_y?-1:1):step<0?(reflect_y?1:-1):0;
    return true;
}
}  // namespace mslug
