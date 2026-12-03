(create-table users (id int) (name text) (age int))

(insert users 1 "alice" 30)
(insert users 2 "bob" 25)
(insert users nil "carol" 41)

(print (select users))
(print (select users :where (> age 28)))
(print (select users :cols (name (* age 2)) :order age :desc t))
(print (count users :where (< age 40)))
(print (get users 2))
(print (get users 99))

(print (update users :set ((age (+ age 1))) :where (= name "bob")))
(print (get users 2))
(print (delete users :where (> age 40)))
(print (select users :cols (id name)))
